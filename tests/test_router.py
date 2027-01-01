"""runtime/play/kr_router.c against routers that are played here: ones that work, each in its way, and ones that do not or mean harm.

What they answer follows the documents (RFC 6887, RFC 6886, the UPnP templates), and so does what is expected of the questions."""
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUTSIDE = "203.0.113.7"                                     # kept for documents (RFC 5737)
SERVICE = "urn:schemas-upnp-org:service:"


def compiler():
    return next((found for name in (os.environ.get("CC", ""), "cc", "gcc", "clang") if name and (found := shutil.which(name))), None)


WIFI_BUTTON = '<?xml version="1.0"?><root xmlns="urn:schemas-upnp-org:device-1-0"><device><deviceType>urn:schemas-wifialliance-org:device:WFADevice:1' \
    "</deviceType><serviceList><service><serviceType>urn:schemas-wifialliance-org:service:WFAWLANConfig:1</serviceType><controlURL>/control?WFAWLANConfig" \
    "</controlURL></service></serviceList></device></root>"


class Router:
    """One on 127.0.0.1. `pcp`, `pmp` and `upnp` say what it speaks and how. It writes down what it was asked and which ports it has."""

    def __init__(self, pcp=None, pmp=None, upnp=None, loses=0, address="127.0.0.1"):
        self.pcp, self.pmp, self.upnp, self.loses, self.address, self.other = pcp, pmp, upnp, loses, address, None
        self.asked, self.ports, self.over = [], dict((upnp or {}).get("ports", {})), False
        self.small, self.search = (socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(2))
        self.web = socket.socket()
        for s in (self.small, self.search, self.web):
            s.bind((address, 0))
            s.settimeout(0.05)
        self.web.listen(16)
        self.delayed = []
        self.threads = [threading.Thread(target=what, daemon=True) for what in (self.hear_small, self.hear_search, self.hear_web)]

    def __enter__(self):
        for t in self.threads:
            t.start()
        return self

    def __exit__(self, *_):
        self.over = True
        for t in self.threads:
            t.join()
        for reply in self.delayed:                      # late replies must finish before the socket is closed
            reply.cancel()
            reply.join()
        for s in (self.small, self.search, self.web):
            s.close()

    @property
    def at(self):
        return f"127.0.0.1:{self.small.getsockname()[1]}:{self.search.getsockname()[1]}"

    @property
    def web_port(self):
        return self.web.getsockname()[1]

    def hear(self, s, size=4096):
        while not self.over:
            try:
                yield s.recvfrom(size)
            except (socket.timeout, ConnectionResetError):
                continue

    # ---- PCP and NAT-PMP

    def hear_small(self):
        for data, whom in self.hear(self.small):
            self.asked.append(("small", data, whom))
            if self.loses:
                self.loses -= 1
                continue
            answer = self.answer_pcp(data) if data[:1] == b"\2" else self.answer_pmp(data)
            for one in answer if isinstance(answer, list) else [answer]:
                if one is not None:
                    self.small.sendto(one, whom)

    def answer_pcp(self, data):
        if self.pcp is None:
            return None if self.pmp is None or self.pmp.get("ignores") else struct.pack(">BBHI", 0, 0x81, 1, 99)
        if "says" in self.pcp:
            return self.pcp["says"](data)
        version, opcode, _, seconds, client = struct.unpack(">BBHI16s", data[:24])
        nonce, kind, inside, outside, _ = struct.unpack(">12sB3xHH16s", data[24:60])
        assert (version, opcode, kind) == (2, 1, 17) and client == b"\0" * 10 + b"\xff\xff\x7f\0\0\1", data
        code, port = self.pcp.get("result", 0), self.pcp.get("port") or outside or inside
        if not code and seconds:
            self.ports[port] = ("127.0.0.1", inside, nonce, seconds)
        elif not code:
            self.ports = {p: v for p, v in self.ports.items() if v[2] != nonce}
        address = b"\0" * 10 + b"\xff\xff" + socket.inet_aton(self.pcp.get("outside", OUTSIDE))
        return struct.pack(">BBBBII12x", 2, 0x81, 0, code, min(seconds, self.pcp.get("seconds", seconds)), 99) + \
            struct.pack(">12sB3xHH", nonce, 17, inside, port) + address

    def answer_pmp(self, data):
        if self.pmp is None:
            return None if self.pcp is None else struct.pack(">BBBBII12x", 2, data[1] | 0x80, 0, 1, 0, 99)
        if "says" in self.pmp:
            return self.pmp["says"](data)
        code = self.pmp.get("result", 0)
        if data == b"\0\0":
            return struct.pack(">BBHI4s", 0, 128, code, 99, socket.inet_aton(self.pmp.get("outside", OUTSIDE)))
        version, opcode, _, inside, outside, seconds = struct.unpack(">BBHHHI", data)
        assert (version, opcode) == (0, 1), data
        port = self.pmp.get("port") or outside or inside
        if not code and seconds:
            self.ports[port] = ("127.0.0.1", inside, "", seconds)
        elif not code:
            self.ports = {p: v for p, v in self.ports.items() if v[1] != inside}
            port = 0
        return struct.pack(">BBHIHHI", 0, 129, code, 99, inside, port, seconds)

    # ---- UPnP

    def hear_search(self):
        for data, whom in self.hear(self.search):
            self.asked.append(("search", data))
            if self.upnp and self.upnp.get("deaf"):
                self.upnp["deaf"] -= 1
                continue
            if self.other:                                  # another device on the network, which is always faster
                self.other.answer_search(data, whom)
            if self.upnp is not None:
                self.answer_search(data, whom)

    def answer_search(self, data, whom):
        wanted = re.search(rb"\r\nST: (\S+)", data)[1].decode()
        for i in range(self.upnp.get("more", 0) if wanted == "upnp:rootdevice" else 0):         # pages about something else
            for kind in (wanted, "urn:schemas-wifialliance-org:device:WFADevice:1"):
                self.search.sendto(f"HTTP/1.1 200 OK\r\nST: {kind}\r\nLOCATION: http://{self.address}:{self.web_port}/wps{i}.xml\r\n\r\n".encode(), whom)
        if wanted.endswith(self.upnp.get("answers", "InternetGatewayDevice:1")):
            place = self.upnp.get("location", "http://{own}:{port}/desc.xml").format(port=self.web_port, own=self.address)
            head = self.upnp.get("search", "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nST: {st}\r\nLocation:  {place} \r\nSERVER: A/1\r\n\r\n")
            answer = head.format(st=wanted, place=place).encode() if isinstance(head, str) else head
            if self.upnp.get("slow"):                       # so that its other pages come first
                reply = threading.Timer(self.upnp["slow"], self.search.sendto, (answer, whom))
                self.delayed.append(reply)
                reply.start()
            else:
                self.search.sendto(answer, whom)

    def hear_web(self):
        while not self.over:
            try:
                line, _ = self.web.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            threading.Thread(target=self.answer_web, args=(line,), daemon=True).start()

    def answer_web(self, line):
        line.settimeout(2)
        try:
            data = b""
            while b"\r\n\r\n" not in data:
                data += line.recv(4096)
            head, _, body = data.partition(b"\r\n\r\n")
            length = re.search(rb"Content-Length: (\d+)", head)
            while length and len(body) < int(length[1]):
                body += line.recv(4096)
            self.asked.append(("web", head.decode(), body.decode()))
            path = head.split()[1].decode()
            if "raw" in self.upnp:
                return self.upnp["raw"](line, path)
            code, text = (200, self.page()) if path == "/desc.xml" else (200, WIFI_BUTTON) if path.startswith("/wps") else \
                self.act(path, head.decode(), body.decode())
            answer, end = text.encode(), "\r\n\r\n"
            style = self.upnp.get("style", "close")
            first = f"HTTP/1.1 {code} {'OK' if code == 200 else 'Internal Server Error'}\r\nCONTENT-TYPE: text/xml"
            if style == "pieces":
                pieces = b"".join(b"%x;note=1\r\n%s\r\n" % (len(p), p) for p in (answer[i:i + 37] for i in range(0, len(answer), 37)))
                line.sendall((first + "\r\nTransfer-Encoding: chunked" + end).encode() + pieces + b"0\r\n\r\n")
            elif style == "keeps":                          # the line stays open, and all comes in small steps
                whole = (first + f"\r\ncontent-length:{len(answer)}" + end).encode() + answer
                for i in range(0, len(whole), 97):
                    line.sendall(whole[i:i + 97])
                    time.sleep(0.001)
            else:
                line.sendall((first + end).encode() + answer)
            if style in ("pieces", "keeps"):
                self.wait_for_end(line)
        except (OSError, IndexError):
            pass
        finally:
            line.close()

    @staticmethod
    def wait_for_end(line):
        try:
            line.recv(1)
        except OSError:
            pass

    def page(self):
        if "page" in self.upnp:
            return self.upnp["page"].format(port=self.web_port)
        one = "<service><serviceType>{}</serviceType><serviceId>urn:upnp-org:serviceId:x</serviceId><SCPDURL>/x.xml</SCPDURL>" \
              "<controlURL>{}</controlURL><eventSubURL>/e</eventSubURL></service>"
        offered = self.upnp.get("services", [("WANIPConnection:1", "/ctl/IPConn")])
        return '<?xml version="1.0"?>\r\n<root xmlns="urn:schemas-upnp-org:device-1-0"><specVersion><major>1</major><minor>0</minor></specVersion>' \
            f"{self.upnp.get('base', '').format(port=self.web_port)}<device><deviceType>urn:schemas-upnp-org:device:InternetGatewayDevice:1</deviceType>" \
            f"<serviceList>{one.format(SERVICE + 'Layer3Forwarding:1', '/ctl/L3F')}</serviceList><deviceList><device><serviceList>" + \
            "".join(one.format(SERVICE + kind, path.format(port=self.web_port)) for kind, path in offered) + \
            "</serviceList></device></deviceList></device></root>"

    def act(self, path, head, body):
        what = re.search(r'\r\nSOAPAction: "(\S+)#(\w+)"', head)
        kind, name = what[1], what[2]
        value = {k: v for k, v in re.findall(r"<New(\w+)>([^<]*)</New", body)}
        assert f'<u:{name} xmlns:u="{kind}">' in body and body.count("</u:" + name + ">") == 1, body

        def error(number):
            return 500, '<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body><s:Fault><faultcode>s:Client</faultcode>' \
                f"<detail><UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>{number}</errorCode>" \
                "<errorDescription>No</errorDescription></UPnPError></detail></s:Fault></s:Body></s:Envelope>"

        def well(**out):
            return 200, f'<s:Envelope><s:Body><u:{name}Response xmlns:u="{kind}">' + \
                "".join(f"<New{k}>{v}</New{k}>" for k, v in out.items()) + f"</u:{name}Response></s:Body></s:Envelope>"

        if name in self.upnp.get("errors", {}):
            return error(self.upnp["errors"][name])
        if name == "GetExternalIPAddress":
            return well(ExternalIPAddress=self.upnp.get("addresses", {}).get(path, self.upnp.get("outside", OUTSIDE)))
        port = int(value["ExternalPort"])
        assert value["Protocol"] == "UDP" and value["RemoteHost"] == "", value
        if name == "GetSpecificPortMappingEntry":
            if port not in self.ports:
                return error(714)
            client, inside, description, seconds = self.ports[port]
            return well(InternalPort=inside, InternalClient=client, Enabled=1, PortMappingDescription=description, LeaseDuration=seconds)
        if name == "DeletePortMapping":
            return well() if self.ports.pop(port, None) else error(714)
        assert name == "AddPortMapping" and value["Enabled"] == "1", (name, value)
        if self.upnp.get("forever") and value["LeaseDuration"] != "0":
            return error(self.upnp["forever"])
        if port in self.upnp.get("taken", ()):
            return error(718)
        self.ports[port] = (value["InternalClient"], int(value["InternalPort"]), value["PortMappingDescription"], int(value["LeaseDuration"]))
        return well()


@unittest.skipUnless(compiler(), "needs a C compiler")
class RouterTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.program = str(Path(cls.folder.name) / "router_run.exe")
        subprocess.run([compiler(), "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                        *(["-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else []),
                        "-I", str(ROOT / "runtime/play"), str(ROOT / "tests/router_run.c"),
                        str(ROOT / "runtime/play/kr_router.c"), *(["-lws2_32"] if os.name == "nt" else []), "-o", cls.program], check=True, timeout=180)

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()

    def run_it(self, router, *what, port=7845):
        result = subprocess.run([self.program, str(port), *(what or ("open", "close"))], env={**os.environ, "KR_ROUTER_AT": router if isinstance(router, str) else router.at},
                                capture_output=True, text=True, timeout=60)
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        return self.read(result.stdout)

    def read(self, text):
        said = [re.fullmatch(r"(\w+): (\w+) how=(.*) inside=(\S*) outside=(\S*):(\d+) lasts=(\d+) ms=(\d+) gateway=(\S+) why=(.*)", line) for line in text.splitlines()]
        self.assertTrue(all(said), text)
        return [dict(what=m[1], result=m[2], how=m[3], inside=m[4], outside=m[5], port=int(m[6]), lasts=int(m[7]), ms=int(m[8]), gateway=m[9], why=m[10]) for m in said]

    def run_with_change(self, router, change, *what):
        """The same, but `change` happens where `what` has "wait"."""
        with subprocess.Popen([self.program, "7845", *what], env={**os.environ, "KR_ROUTER_AT": router.at}, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as process:
            lines = [process.stdout.readline() for _ in what[:what.index("wait")]]
            change()
            process.stdin.write("\n")
            process.stdin.close()
            text = "".join(lines) + process.stdout.read()
        self.assertEqual(process.returncode, 0)
        return self.read(text)

    def run_all(self, cases, *what):
        """Many routers at the same time, for most of it is waiting: what each one is called, itself, and what was said of it"""
        def one(case):
            with Router(**case[1]) as r:
                return case[0], r, self.run_it(r, *what)
        with ThreadPoolExecutor(12) as pool:
            return list(pool.map(one, cases))

    def opened(self, said, how, port=7845, lasts=3600):
        self.assertEqual({k: said[k] for k in ("result", "how", "inside", "outside", "port", "lasts")},
                         dict(result="open", how=how, inside="127.0.0.1", outside=OUTSIDE, port=port, lasts=lasts))

    def test_finds_the_router(self):
        """The one that this machine really has, as the system's own tools name it. Told to stop before the first word, it says nothing to it."""
        if sys.platform == "win32":
            routes = re.findall(r"\s0\.0\.0\.0 +0\.0\.0\.0 +([\d.]+) +([\d.]+) +(\d+)", subprocess.run(["route", "print", "-4", "0.0.0.0"], capture_output=True, text=True).stdout)
            wanted = min(routes, key=lambda route: int(route[2]))[0] if routes else ""
        elif sys.platform == "darwin":
            wanted = re.search(r"gateway: ([\d.]+)\n|$", subprocess.run(["route", "-n", "get", "default"], capture_output=True, text=True).stdout)[1]
        else:
            routes = [line.split() for line in Path("/proc/net/route").read_text().splitlines()[1:]]
            wanted = min(((int(r[6]), socket.inet_ntoa(struct.pack("=I", int(r[2], 16)))) for r in routes if r[1] == r[7] == "00000000"), default=(0, ""))[1]
        if not wanted:
            self.skipTest("this machine has no router")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect((wanted, 9))
            own = s.getsockname()[0]
        env = {k: v for k, v in os.environ.items() if k != "KR_ROUTER_AT"}
        said = self.read(subprocess.run([self.program, "7845", "stop=0", "open"], env=env, capture_output=True, text=True, timeout=60, check=True).stdout)[0]
        self.assertEqual((said["result"], said["gateway"], said["inside"]), ("stopped", wanted, own))
        self.assertEqual(subprocess.run([self.program, "7845", "inside"], env=env, capture_output=True, text=True, timeout=60).stdout.split()[0], own)
        with Router(pcp={}, pmp={}, upnp={}) as r:
            self.assertEqual(self.run_it(r, "stop=0", "open")[0]["result"], "stopped")
            self.assertEqual(r.asked, [])

    # ---- routers that do it

    def test_pcp(self):
        with Router(pcp={}) as r:
            opened, _, closed = self.run_it(r, "open", "renew", "close")
            self.opened(opened, "PCP")
            self.assertLess(max(opened["ms"], closed["ms"]), 1000)
            self.assertEqual(closed["result"], "open")      # The router has confirmed it.
            asked = [a[1] for a in r.asked if a[0] == "small"]
            self.assertEqual(len(asked), 3)                 # and nothing in the older language
            for data, seconds, outside in zip(asked, (3600, 3600, 0), (7845, 7845, 0)):
                self.assertEqual(len(data), 60)
                self.assertEqual(struct.unpack(">I", data[4:8])[0], seconds)
                self.assertEqual(struct.unpack(">HH", data[40:44]), (7845, outside))
                self.assertEqual(data[24:36], asked[0][24:36])                  # the same nonce, or it is somebody else's port
                self.assertEqual((data[2:4], data[37:40], data[44:60]), (b"\0\0", b"\0\0\0", b"\0" * 10 + b"\xff\xff\0\0\0\0"))
            self.assertNotEqual(asked[0][24:36], b"\0" * 12)
            self.assertEqual(r.ports, {})

    def test_pcp_gives_another_port_for_a_shorter_time(self):
        with Router(pcp={"port": 40001, "seconds": 600}) as r:
            opened, renewed = self.run_it(r, "open", "renew")
            self.opened(opened, "PCP", 40001, 600)
            self.opened(renewed, "PCP", 40001, 600)
            self.assertEqual(r.ports[40001][:2], ("127.0.0.1", 7845))
            self.assertEqual(struct.unpack(">H", [a[1] for a in r.asked if a[0] == "small"][1][42:44])[0], 40001)     # the one it has

    def test_nat_pmp(self):
        for how in ({}, {"ignores": True}):                 # It knows that there is a newer language, or says nothing at all.
            with self.subTest(how), Router(pmp=how) as r:
                opened, renewed, closed = self.run_it(r, "open", "renew", "close")
                self.opened(opened, "NAT-PMP")
                self.opened(renewed, "NAT-PMP")
                self.assertLess(opened["ms"], 1400)         # and has not waited for the end of all the tries
                self.assertEqual(r.ports, {})
                asked = [a[1] for a in r.asked if a[0] == "small" and a[1][:1] == b"\0"]
                self.assertIn(b"\0\0", asked)
                self.assertIn(struct.pack(">BBHHHI", 0, 1, 0, 7845, 7845, 3600), asked)
                self.assertEqual(asked[-1], struct.pack(">BBHHHI", 0, 1, 0, 7845, 0, 0))

    def test_nat_pmp_gives_another_port(self):
        with Router(pmp={"port": 50000}) as r:
            self.opened(self.run_it(r)[0], "NAT-PMP", 50000)

    def test_lost_datagrams(self):
        for loses in (1, 2, 3):
            for speaks in ({"pcp": {}}, {"pmp": {}}):
                with self.subTest(loses=loses, **speaks), Router(**speaks, loses=loses) as r:
                    self.opened(self.run_it(r, "open")[0], "PCP" if "pcp" in speaks else "NAT-PMP")

    def test_lost_search(self):
        with Router(upnp={"deaf": 5}) as r:                 # all of the first round
            self.opened(self.run_it(r, "open")[0], "UPnP")

    def test_answers_only_to_one_search(self):
        for answers in ("InternetGatewayDevice:2", "WANIPConnection:1", "WANPPPConnection:1", "upnp:rootdevice"):
            with self.subTest(answers), Router(upnp={"answers": answers}) as r:
                self.opened(self.run_it(r, "open")[0], "UPnP")

    def test_upnp(self):
        for style in ("close", "pieces", "keeps"):
            with self.subTest(style), Router(upnp={"style": style}) as r:
                opened, renewed = self.run_it(r, "open", "renew")
                self.opened(opened, "UPnP")
                self.opened(renewed, "UPnP")
                self.assertLess(opened["ms"], 3300)         # It has the router, and waits for no other device.
                self.assertEqual(r.ports, {7845: ("127.0.0.1", 7845, "Afterglow v1  more a name that g", 3600)})
                r.asked.clear()
                self.run_it(r)
                self.assertEqual(r.ports, {})
                heads = [head for kind, head, *_ in r.asked if kind == "web"]
                self.assertEqual([re.search(r"#(\w+)", h)[1] if "#" in h else h.split()[0] for h in heads],
                                 ["GET", "GetExternalIPAddress", "GetSpecificPortMappingEntry", "AddPortMapping", "DeletePortMapping"])
                for head in heads:
                    self.assertIn(f"\r\nHost: 127.0.0.1:{r.web_port}\r\n", head)
                    self.assertTrue(head.startswith(("GET /desc.xml HTTP/1.1\r\n", "POST /ctl/IPConn HTTP/1.1\r\n")), head)
                    self.assertEqual(head.startswith("POST"), '\r\nContent-Type: text/xml; charset="utf-8"\r\n' in head)

    def test_upnp_searches(self):
        with Router() as r:
            self.run_it(r, "open")
            asked = {a[1].decode() for a in r.asked if a[0] == "search"}
            self.assertEqual({re.search(r"\r\nST: (\S+)\r\n", text)[1] for text in asked},
                             {"urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                              SERVICE + "WANIPConnection:1", SERVICE + "WANPPPConnection:1", "upnp:rootdevice"})
            for text in asked:
                self.assertTrue(text.startswith("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: "), text)
                self.assertTrue(text.endswith("\r\n\r\n"))

    def test_upnp_for_ever(self):
        for said in (725, 402, 501):                        # "OnlyPermanentLeasesSupported", and what others say when they mean that
            with self.subTest(said), Router(upnp={"forever": said}) as r:
                opened, renewed = self.run_it(r, "open", "renew")
                self.opened(opened, "UPnP", lasts=0)
                self.opened(renewed, "UPnP", lasts=0)
                self.assertEqual(r.ports[7845][3], 0)
                self.run_it(r)                              # The next start finds its own from the last one, and takes it back.
                self.assertEqual(r.ports, {})

    def test_upnp_port_of_somebody_else(self):
        other = ("192.168.1.77", 7845, "Something else", 0)
        with Router(upnp={"ports": {7845: other, 7846: ("127.0.0.1", 9999, "Another game", 0)}}) as r:
            opened, renewed, _ = self.run_it(r, "open", "renew", "close")
            self.opened(opened, "UPnP", 7847)
            self.opened(renewed, "UPnP", 7847)
            self.assertEqual(sorted(r.ports), [7845, 7846])
            self.assertEqual(r.ports[7845], other)
        with Router(upnp={"taken": (7845, 7846, 7847, 7848)}) as r:         # not in the list, but the router says so
            opened = self.run_it(r, "open")[0]
            self.assertEqual((opened["result"], opened["how"]), ("open", "UPnP"))
            self.assertGreaterEqual(opened["port"], 49152)
        with Router(upnp={"taken": (65535,)}) as r:
            opened = self.run_it(r, "open", port=65535)[0]
            self.assertEqual((opened["result"], opened["port"]), ("open", 65535 + 1 - 16384))

    def test_upnp_keeps_its_port(self):
        """Friends have been told that one, so it stays when the usual one becomes free, and is opened again if the router has lost it."""
        with Router(upnp={"ports": {7845: ("192.168.1.77", 1, "x", 0)}}) as r:
            opened, renewed = self.run_with_change(r, r.ports.clear, "open", "wait", "renew")
            self.opened(opened, "UPnP", 7846)
            self.opened(renewed, "UPnP", 7846)
            self.assertEqual(list(r.ports), [7846])
            r.ports.clear()
            self.opened(self.run_it(r)[0], "UPnP", 7845)    # Another start may have the usual one again.

    def test_upnp_done_by_hand(self):
        mine = {7845: ("127.0.0.1", 7845, "my own rule", 0)}
        with Router(upnp={"ports": mine}) as r:
            opened, *_ = self.run_it(r, "open", "renew", "close")
            self.opened(opened, "by hand", lasts=0)
            self.assertEqual(r.ports, mine)
            self.assertFalse([h for k, h, *_ in r.asked if k == "web" and ("AddPort" in h or "DeletePort" in h)])

    def test_upnp_that_cannot_list(self):
        with Router(upnp={"errors": {"GetSpecificPortMappingEntry": 401}}) as r:
            self.opened(self.run_it(r)[0], "UPnP")

    def test_upnp_with_two_ways_out(self):
        two = [("WANIPConnection:1", "/ctl/a"), ("WANPPPConnection:1", "/ctl/b")]
        with Router(upnp={"services": two, "addresses": {"/ctl/a": "0.0.0.0"}}) as r:
            self.opened(self.run_it(r)[0], "UPnP")
            self.assertEqual({h.split()[1] for k, h, *_ in r.asked if k == "web" and "AddPort" in h}, {"/ctl/b"})
            self.assertIn("WANPPPConnection:1#AddPortMapping", "".join(h for k, h, *_ in r.asked if k == "web"))

    def test_upnp_places(self):
        base = "<URLBase>http://{}</URLBase>".format
        cases = (("", "ctl/x", "/ctl/x"), ("", "http://127.0.0.1:{port}/a?b=1&amp;c", "/a?b=1&c"), (base("127.0.0.1:{port}/deep/er/"), "x", "/deep/er/x"),
                 (base("127.0.0.1:{port}"), "/x", "/x"), (base("127.0.0.1:{port}/deep/er"), "x", "/deep/x"), (base("192.0.2.9/deep/"), "x", "/x"))
        for (first, control, wanted), r, said in self.run_all([(c, {"upnp": {"base": c[0], "services": [("WANIPConnection:2", c[1])]}}) for c in cases]):
            with self.subTest(control, base=first):
                self.opened(said[0], "UPnP")
                self.assertEqual({h.split()[1] for k, h, *_ in r.asked if k == "web" and h.startswith("POST")}, {wanted})

    def second(self):
        try:
            return Router(upnp={}, address="127.0.0.2")
        except OSError:
            self.skipTest("this system has only one address of its own")

    def test_second_device(self):
        """There may be others that offer the same. The router is asked first, and the others only if it does not do it."""
        with self.second() as other, Router(upnp={}) as r:
            r.other = other
            self.opened(self.run_it(r, "open")[0], "UPnP")
            self.assertEqual((list(r.ports), other.ports, [a for a in other.asked if a[0] == "web"]), ([7845], {}, []))
        with self.second() as other, Router() as r:
            r.other = other
            self.opened(self.run_it(r, "open")[0], "UPnP")
            self.assertEqual(list(other.ports), [7845])
        with self.second() as other, Router(upnp={"errors": {"AddPortMapping": 606}}) as r:
            r.other = other
            self.opened(self.run_it(r, "open")[0], "UPnP")
            self.assertEqual((other.ports[7845][3], r.ports), (3600, {}))               # What the first one refuses is asked of the next anew.

    def test_more_than_one_page(self):
        """A router can have a page about something else, the button for its Wi-Fi for example, and that one may come first."""
        for slow in (0, 0.4):
            with self.subTest(slow=slow), Router(upnp={"more": 1, "answers": "WANPPPConnection:1", "slow": slow}) as r:
                self.opened(self.run_it(r, "open")[0], "UPnP")
        with self.second() as other, Router(upnp={"slow": 0.4}) as r:                   # Others with many pages take nobody's place.
            r.other = other
            other.upnp.update(more=9, answers="nothing")
            self.opened(self.run_it(r, "open")[0], "UPnP")
            self.assertEqual((list(r.ports), [a for a in other.asked if a[0] == "web"]), ([7845], []))

    # ---- routers that do not

    def test_switched_off(self):
        """It answers, but among its pages is none for this. Whoever else has one is asked, and what it says in another language counts more."""
        off = {"more": 2, "answers": "nothing"}
        cases = [("off", "", {"upnp": off}), ("refused", "PCP result 2", {"pcp": {"result": 2}, "upnp": off}),
                 ("refused", "UPnP error 606", {"upnp": {"more": 1, "errors": {"AddPortMapping": 606}}}),
                 ("off", "", {"upnp": {"services": [("WANCommonInterfaceConfig:1", "/ctl/common")]}})]
        for (result, why), r, said in self.run_all([(case[:2], case[2]) for case in cases], "open"):
            with self.subTest(result, why=why):
                self.assertEqual((said[0]["result"], said[0]["why"], r.ports), (result, why, {}))
        with self.second() as other, Router(upnp=off) as r:
            r.other = other
            self.opened(self.run_it(r, "open")[0], "UPnP")
        with self.second() as other, Router() as r:         # Somebody else's page says nothing about the router.
            r.other = other
            other.upnp = off
            self.assertEqual(self.run_it(r, "open")[0]["result"], "silent")

    def test_behind_another_one(self):
        for outside in ("192.168.0.2", "10.1.2.3", "172.31.0.1", "100.64.0.1", "100.127.255.254", "169.254.1.1", "192.0.0.4"):
            with self.subTest(outside), Router(pcp={"outside": outside}) as r:
                opened, closed = self.run_it(r)
                self.assertEqual((opened["result"], opened["outside"], r.ports, closed["result"]), ("behind", outside, {}, "open"))
        for outside in ("172.32.0.1", "100.128.0.1", "192.169.0.1", "11.0.0.1", "223.255.255.1"):
            with self.subTest(outside), Router(pcp={"outside": outside}) as r:
                self.assertEqual(self.run_it(r)[0]["result"], "open")
        with Router(upnp={"outside": "192.168.100.2"}) as r:
            opened, renewed, _ = self.run_it(r, "open", "renew", "close")
            self.assertEqual((opened["result"], renewed["result"], r.ports), ("behind", "behind", {}))

    def test_refused(self):
        cases = [("PCP result 2", {"pcp": {"result": 2}}), ("NAT-PMP result 2", {"pmp": {"result": 2}}),
                 ("UPnP error 606", {"upnp": {"errors": {"AddPortMapping": 606}}}), ("UPnP: the router is not connected", {"upnp": {"outside": "0.0.0.0"}}),
                 ("UPnP: the ports are taken", {"upnp": {"taken": range(65536)}})]
        for why, r, (opened, closed) in self.run_all(cases):
            with self.subTest(why):
                self.assertEqual((opened["result"], opened["why"], opened["how"], r.ports), ("refused", why, "", {}))
                self.assertEqual(opened["outside"], OUTSIDE if "606" in why or "taken" in why else "")
                self.assertEqual(closed["result"], "silent")                    # There was nothing to close.
                self.assertLess(closed["ms"], 500)
        with Router(pcp={"result": 2}, pmp={"result": 3}, upnp={}) as r:                    # One language is off in it, another on.
            self.opened(self.run_it(r)[0], "UPnP")

    def test_nobody_there(self):
        with Router() as r:
            opened, closed = self.run_it(r)
            self.assertEqual((opened["result"], opened["how"], opened["outside"]), ("silent", "", ""))
            self.assertLess(opened["ms"], 6000)
            self.assertLess(closed["ms"], 500)
        opened, _ = self.run_it("127.0.0.1:9:9")            # where nobody listens
        self.assertEqual(opened["result"], "silent")

    def test_gone_when_it_is_to_be_closed(self):
        for speaks in ({"pcp": {}}, {"pmp": {}}, {"upnp": {}}):
            with self.subTest(speaks), Router(**speaks) as r:
                def gone():
                    r.pcp = r.pmp = None
                    r.upnp = {"raw": lambda line, path: time.sleep(3)}
                opened, closed = self.run_with_change(r, gone, "open", "wait", "close")
                self.assertEqual((opened["result"], closed["result"]), ("open", "silent"))
                self.assertLess(closed["ms"], 2900)

    def test_gone_when_it_is_to_be_renewed(self):
        for speaks, how in (({"pcp": {}}, "PCP"), ({"pmp": {}}, "NAT-PMP"), ({"upnp": {}}, "UPnP")):
            with self.subTest(how), Router(**speaks) as r:
                def gone():
                    r.pcp = r.pmp = r.upnp = None
                    r.web.close()
                opened, renewed, _ = self.run_with_change(r, gone, "open", "wait", "renew", "close")
                self.assertEqual(renewed["result"], "silent")
                self.assertEqual((renewed["port"], renewed["outside"]), (opened["port"], opened["outside"]))

    def test_given_back_after_being_told_to_stop(self):
        for speaks in ({"pcp": {}}, {"pmp": {}}, {"upnp": {}}):
            with self.subTest(speaks), Router(**speaks) as r:
                self.assertEqual([said["result"] for said in self.run_it(r, "open", "stop=0", "close")], ["open"] * 2)
                self.assertEqual(r.ports, {})

    def test_told_to_stop(self):
        with Router(upnp={"raw": lambda line, path: time.sleep(5)}) as r:
            for after in (100, 1700):
                opened = self.run_it(r, f"stop={after}", "open")[0]
                self.assertEqual(opened["result"], "stopped")
                self.assertLess(opened["ms"], after + 1200)

    # ---- and ones that mean harm

    def test_speaks_only_for_itself(self):
        """Whoever answers a search could otherwise have every player's PC ask any address."""
        with self.second() as other:
            there = f"http://127.0.0.2:{other.web_port}/"
            for upnp in ({"location": there + "desc.xml"}, {"services": [("WANIPConnection:1", there + "ctl")]}):
                with self.subTest(upnp), Router(upnp=upnp) as r:
                    self.assertEqual(self.run_it(r)[0]["result"], "silent")
                    self.assertEqual((other.asked, other.ports), ([], {}))
            with Router(upnp={"base": f"<URLBase>{there}</URLBase>"}) as r:
                self.opened(self.run_it(r)[0], "UPnP")
                self.assertEqual((other.asked, other.ports), ([], {}))

    def test_places_that_are_none(self):
        controls = ("http://192.0.2.1:{port}/x", "http://localhost:{port}/x", "//127.0.0.1/x y", "/x HTTP/1.1&#13;&#10;Evil: 1", "/x HTTP/1.1\r\nEvil: 1",
                    "https://127.0.0.1:{port}/x", "http://127.0.0.1.example/x", "http://127.0.0.1:0/x", "http://127.0.0.1:99999/x")
        for control, r, said in self.run_all([(c, {"upnp": {"services": [("WANIPConnection:1", c)]}}) for c in controls]):
            with self.subTest(control):
                self.assertEqual(said[0]["result"], "silent")
                self.assertEqual([h.split()[0] for k, h, *_ in r.asked if k == "web"], ["GET"])
        places = ("http://127.0.0.1:{port}/a b", "http://127.0.0.1:{port}/a\tb", "ftp://127.0.0.1/", "http://127.0.0.1:{port}/" + "x" * 270,
                  "http://127.0.0.1:{port}/" + "x" * 400, "", "http://", "http://1.2.3/")
        for place, r, _ in self.run_all([(p, {"upnp": {"location": p}}) for p in places]):
            with self.subTest(place):
                self.assertEqual([h for k, h, *_ in r.asked if k == "web"], [])

    def test_what_is_no_answer(self):
        """Short, wrong, late and endless ones. Each ends in time, and none leaves a port open that it does not know of."""
        def drip(line, path):
            line.sendall(b"HTTP/1.1 200 OK\r\n")
            for _ in range(300):
                line.sendall(b"X: y\r\n")
                time.sleep(0.1)

        def flood(line, path):
            line.sendall(b"HTTP/1.1 200 OK\r\n\r\n" + b"<service>" * 300000)

        def lies(line, path):
            line.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 99999999999999999999\r\nTransfer-Encoding: chunked\r\n\r\nFFFFFFFFFFFFFFFF\r\n<a>")

        cases = [("drip", drip), ("flood", flood), ("lies", lies), ("hangs up", lambda line, path: None), ("zeroes", lambda line, path: line.sendall(b"\0" * 9000)),
                 ("no head", lambda line, path: line.sendall(b"<service>")), ("teapot", lambda line, path: line.sendall(b"HTTP/1.1 418 No\r\n\r\n"))]
        for name, _, said in self.run_all([(name, {"upnp": {"raw": raw}}) for name, raw in cases]):
            with self.subTest(name):
                self.assertIn(said[0]["result"], ("silent", "refused"))
                self.assertLess(said[0]["ms"], 9000)
        kind = f"<serviceType>{SERVICE}WANIPConnection:"
        pages = ("", "<", "<service", "<service>", "<service></service>", "<service/>", "<service><controlURL>/x</controlURL></service>", "</service>" * 100,
                 f"<service>{kind}1</serviceType></service>", f"<service>{kind}9</serviceType><controlURL>/x</controlURL></service>", "<service>" + "x" * 5000 + "</service>")
        for page, r, said in self.run_all([(page, {"upnp": {"page": page}}) for page in pages]):
            with self.subTest(page[:60]):
                self.assertEqual(said[0]["result"], "silent")
                self.assertEqual([h.split()[0] for k, h, *_ in r.asked if k == "web"], ["GET"])

    def test_datagrams_without_end(self):
        """Somebody sends and sends. The time is up all the same."""
        def rain(s, whom, what):
            until = time.monotonic() + 12
            while time.monotonic() < until and not r.over:
                try:
                    s.sendto(what, whom)
                except OSError:                             # The other side has gone, as it should.
                    return
                time.sleep(0.001)

        class Rains(Router):
            def answer_pcp(self, data):
                threading.Thread(target=rain, args=(self.small, self.asked[-1][2], b"\2\x81" + b"\0" * 58), daemon=True).start()

            def answer_search(self, data, whom):
                threading.Thread(target=rain, args=(self.search, whom, b"HTTP/1.1 200 OK\r\nST: x\r\n\r\n"), daemon=True).start()

        with Rains(pcp={}, upnp={}) as r:
            opened, _ = self.run_it(r)
            self.assertEqual(opened["result"], "silent")
            self.assertLess(opened["ms"], 6000)

    def test_datagrams_that_make_no_sense(self):
        good_pcp, good_pmp = Router(pcp={}), Router(pmp={})
        for s in (good_pcp.small, good_pcp.search, good_pcp.web, good_pmp.small, good_pmp.search, good_pmp.web):
            s.close()

        def other_nonce(data):
            answer = good_pcp.answer_pcp(data)
            return answer[:24] + b"\7" * 12 + answer[36:]

        def other_port(data):
            answer = good_pcp.answer_pcp(data)
            return answer[:40] + b"\1\1" + answer[42:]

        def port_only(data):
            return good_pmp.answer_pmp(data) if len(data) > 2 else None

        nothing = {"says": lambda d: None}
        newer = [("empty", lambda d: b""), ("short", lambda d: good_pcp.answer_pcp(d)[:59]), ("another's", other_nonce), ("another port", other_port),
                 ("our own question", lambda d: d), ("long", lambda d: b"\2\x81" + b"\0" * 1400), ("many", lambda d: [b"\2", b"\2\x81\0\0", b"\0\x81\0\0"] * 50)]
        older = [("short", lambda d: good_pmp.answer_pmp(d)[:11]), ("another port", lambda d: port_only(d)[:8] + b"\1\1" + port_only(d)[10:] if len(d) > 2 else None),
                 ("only its address", lambda d: None if port_only(d) else good_pmp.answer_pmp(d))]
        for name, _, said in self.run_all([(name, {"pcp": {"says": says}, "pmp": nothing}) for name, says in newer] + [(name, {"pcp": nothing, "pmp": {"says": says}}) for name, says in older]):
            with self.subTest(name):
                self.assertEqual(said[0]["result"], "silent")
        with Router(pcp=nothing, pmp={"says": port_only}) as r:
            opened, _ = self.run_it(r)                      # It passes the port on, and keeps its address to itself.
            self.assertEqual((opened["result"], opened["how"], opened["outside"]), ("open", "NAT-PMP", ""))


if __name__ == "__main__":
    unittest.main()
