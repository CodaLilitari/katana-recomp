# Online play

Two to four players, each on their own machine, play a game's multiplayer modes over the internet: the same split screen, every player at their own controller. The code is [`kr_net.c`](../runtime/play/kr_net.c), used by the [play front end](play.md); it needs nothing but the operating system's sockets.

## How it works

**Every machine runs the whole game.** A run is a pure function of the disc and the controller readings, frame by frame: time is virtual, and nothing a host does reaches the game except through its controllers and a frame it reads back, which is drawn the same on every machine ([state.md](state.md)). So if every machine gives the game the same readings at the same frames, every machine plays the same game, and only the readings need to travel: six bytes a player a frame.

**Lockstep, with input delay.** At frame F each machine takes its own player's reading and makes it the reading for frame F + delay, and sends it at once, while it still waits for the frame's time. Frame F starts only once every player's reading for it is in; until then the machine waits, still drawing its window and listening for Esc. With a delay of 3 frames (50 ms at 60 frames a second) a reading has 50 ms to arrive before anyone waits: enough on a local network, and across a city or a country on a good line. The first frames, up to the delay, have no readings to wait for: nothing is pressed.

**One player hosts.** The others send their readings to the host, and the host sends everyone's on to everyone, so only the host needs a port the others can reach. Packets are UDP. Each one carries every reading the other side has not acknowledged yet, and the acknowledgements ride on the packets going the other way, so a lost packet costs only the time to the next one (16 ms), and nothing has to be asked for again. Nothing heard from a player for 15 seconds ends the session.

**Out of step is caught.** Every 30 frames each machine takes the game's fingerprint (`kr_state_hash` of the GAME parts, [state.md](state.md)) and sends it with its readings; the host compares them with its own, and tells everyone the first frame at which two differ. The window says so, and a run that went out of step exits with status 5. It should never happen; when it does, it means something other than the readings reached a game, and `--save-state` on both machines with [`tools/state_diff.py`](state.md#when-two-fingerprints-differ) shows what.

**Rollback, if asked for.** With `--rollback FRAMES` a machine waits for no one: [below](#rollback).

**Who may join.** The host checks a digest of the dispatch tables and the enhanced game's optional rules revision. A different build or a full room refuses the guest. Players still need the same disc, native libraries and gameplay options. The simulation fingerprints provide a further check every 30 frames.

**Three or four** come one after the other. Whoever is early gets no WELCOME yet but WAITING, once a second, and the window says for how many it waits. Someone who leaves again makes room for another. The game begins for all when the last one is in.

**What the runtime does** has a number as well, `KR_NET_MACHINE`. HELLO and WELCOME end with it. With three or four players everyone needs the same one. Two players on the instruction clock can use versions 1 and 2 together. The newer one can do as the older one did, before [the fourth controller](maple.md#the-fourth-controller).

The frame clock uses number 3. A player cannot switch clocks during the handshake. [`code_identity`](../runtime/play/kr_play.c) also includes a tag for that clock, its patience limit and a revision of the waiting loops. Even a host from before that change can refuse a different clock on the identity alone, including in a two-player game.

**Optional resources.** An enhanced game can call `kr_overlay_register_net_features` at startup with a rules revision and a local probe. Each bit should describe a single verified resource version. Resource presence must stay out of the build identity so players with different installs can play together. Before polling, the player calls `kr_net_offer` with the probe result. Byte 7 of KRNP HELLO carries a guest's offer. Once the last player is in, the host works out what everybody has and returns that in byte 7 of every WELCOME, including retries. The guest rejects unsupported bits. `kr_overlay_net_features()` returns the same mask during simulation and rollback. A missing probe and classic mode select zero. The relay forwards the existing packets unchanged.

**A port.** A build whose game has [its own code in C](port.md) leaves other values than a recompiled one in registers and stack that nobody reads, and the fingerprints cover those too. They are taken at the end of a frame, which may be [in the middle of that C](state.md#c-that-waits), so it also has to be possible in the same places. So HELLO ends with a number for both (`kr_port_revision` and `KR_SAFE_POINT_RULES`), and the host's WELCOME repeats it if the host has the same. If so both run the C, if not both run the recompiled routines (`kr_net_offer_port`, `kr_net_same_port`). Builds from before 22 December 2026 send shorter packets and ignore the end of longer ones, so they play with newer ones as before. With three or four players all of them need it. `last-run.log` says which it was: `online: port 12345678: both have it`.

**A game's menu over a session.** A game's own overlay ([`kr_overlay.h`](../runtime/include/kr/kr_overlay.h)) can put a menu over an online game, to leave it for example. The game cannot stop for one player, so it goes on behind the menu on every machine, and the player who opened it has let go of their controller until it closes. What the overlay shows is that machine's own: a game must not let an open menu change what the game does online, or the machines go out of step. Until 21 December an open menu skipped the network, which left a gap in that player's readings and ended the session.

## Playing

```sh
kr_play 1ST_READ.BIN --disc TRACKS --host 7845 --open-port     # the host: player one, port A
kr_play 1ST_READ.BIN --disc TRACKS --join 203.0.113.5:7845      # player two, port B
```

`--online-players N` (2 to 4, default 2) and `--input-delay FRAMES` (1 to 30, default 3) go with `--host`; the others learn them when they join. Each machine plays one controller, port A for the host and B, C and D for the others in the order they join, with its own [bindings](input.md): the keyboard, the mouse or a gamepad, as alone. The game starts when everyone is in, from power-on on every machine at once. `--host 0` takes any free port and says which; `--host 127.0.0.1:7845` listens on this machine alone, which is enough to try it with two windows.

- **The host's port** must be reachable. On one network nothing is needed. For friends elsewhere the host's router has to let them in: `--open-port`, or a button on [the page](#waiting) that is there until everybody has come, has it asked to, [as far as it can be asked](#the-router). Else forward that UDP port to the host's machine in the router's settings.
- **No memory units** (`--memory`) and no `--load-state` online: every machine has to start the same, and a unit is outside the machine's state. The front end refuses them.
- **F9 does nothing online** (one machine alone cannot go back); F5 still saves.
- **Delay.** If the window often says "waiting for the others", raise `--input-delay` on the host: each frame of delay is 16.7 ms more for a reading to arrive, and that much later between pressing and the game seeing it.

## Waiting

While players are still to come the window shows a page of its own, whatever game it is ([`kr_waiting.c`](../runtime/play/kr_waiting.c)).

- **Whoever hosts** sees who is missing and at which address friends on the same network join. For those elsewhere there is a button that has [the router](#the-router) asked, and nothing is asked of it before. After that another one copies `ADDRESS:PORT`, to be sent to them.
- **Whoever joins** sees whether the host has answered. After eight seconds without an answer the page says what may be wrong. A guest who has come from a menu of the game may be there before the host, for as long as it takes. From the command line it is over after a minute, as before.
- **Show it** reveals the public address. Copying leaves visibility alone even when the clipboard is unavailable. **Copy failed. Retry** offers another attempt. If the router reports only a public port, the page displays it alongside the instructions for looking up the public address. [The waiting page tests](../tests/test_waiting.c) cover each case. The log omits the router's address.
- **Keys, the mouse and a gamepad** work there. What is pressed in the first 0.7 seconds does not count, or the Enter that chose "Host game" could press a button here.
- **Leaving it**, with Esc or B, leads back into the game if a menu of the game went online. `kr_overlay_launch_online` starts the program anew with `--from-menu` for that. If it comes to nothing, because the host has another build, say, the page tells why and has a button to try again. From the command line the program ends as before, with status 3 if it has come to nothing.

Two things for a game's own menu, in [`kr_overlay.h`](../runtime/include/kr/kr_overlay.h): `kr_overlay_last_online` says with what the player went online last, so nobody has to type an address again after coming back. It is handed on from one start to the next, and gone when the game is closed. And Ctrl+V brings what was copied elsewhere as a single `KR_EV_TEXT` with a whole line in it, so a menu that asks for an address should take `ADDRESS:PORT`.

For tests, `KR_PLAY_WAITING=MS:WHAT,...` [stages input](input.md#staging-input-yourself) on this page as `KR_PLAY_INPUT` does in the game, but by milliseconds, and `shot=FILE.ppm` saves the window.

## The router

A machine at home has an address that only its own network knows. The router has the one that others can reach, and lets nobody in whom nobody has asked for. Many can be asked to pass a port on by a program on the network. [`kr_router.c`](../runtime/play/kr_router.c) does that, once the player has said so, in the three languages there are: PCP ([RFC 6887](https://www.rfc-editor.org/rfc/rfc6887)), NAT-PMP ([RFC 6886](https://www.rfc-editor.org/rfc/rfc6886)) and UPnP's Internet Gateway Device. It is written from these documents, and needs only the operating system's sockets.

- **The host requests one UDP port** for one hour. The [renewal worker](../runtime/play/kr_way_in.c) asks again halfway through the actual grant, even if the router grants just a few seconds. The [timeout](../runtime/play/kr_way_in.h) is capped at twelve hours. Leaving the session asks the router to remove the mapping. If the application exits abruptly, a timed grant expires on the router's schedule.
- **Some routers know no hours** (UPnP's error 725, or another one: whatever refuses is asked once more without a time). There it stays open until it is given back. If that did not happen, the next time that this machine hosts, with the same address, takes it over and gives it back. Nothing listens on it in between.
- **It takes nothing from anybody.** UPnP lets it look first who has a port. If that is another machine or another program, it takes one of the next three, or a high one, and the page shows the number that friends need. A rule that the player has made in the router for this port is used as it is, and never removed.
- **What the page says if it does not work:** the router refuses, has UPnP turned off, does not answer, or has let the port through but is behind another one, a second one in the house or the provider's. That last thing shows in its address, which is not a public one then. A provider that shares one address among many customers is the usual reason. Then somebody else can host, or [a relay](#not-yet) would be needed.
- **What it cannot know:** whether a friend really gets in. A firewall may still be in the way, on the machine or at the provider. No server outside is asked, since that would need one that somebody runs.
- **Whoever answers may mean harm.** So every answer has a size and a time after which nobody waits for it. A device is only spoken to at the address that its answer came from. Of what it says only numbers, addresses and the place of its control page are used. With PCP an answer has to repeat a secret of twelve bytes.

`last-run.log` has what came of it: `online: the way in: open: UDP port 7845 for our 7845 (UPnP)`, and `closed again` at the end.

**With a real router** (31 December 2026, from Windows 11). A home router whose own software is MiniUPnPd 2.2.0 opened the port, renewed it and closed it again in each of the three languages, one after the other. Before that it had UPnP turned off, and then only its page for the Wi-Fi's button answered the search. The first try took that for the router's only answer and called it silent. Since then the search goes on after such a page, and the player reads that UPnP is off. All others that this has met are played by a test. Routers differ a lot in what they do with UPnP. If one refuses that should not, the log has its error number.

## Rollback

Lockstep makes every frame wait for the latest reading: on a line slower than the delay, the game stutters. With `--rollback FRAMES` (1 to 30) a machine plays each frame at once. A reading of another player that is not in yet is guessed: that player goes on doing what they last did, which is right far more often than not (a stick held, nothing pressed). The machine takes a [rewind checkpoint](state.md#rewinding) at every frame's safe point. When a reading comes in that is not what was guessed, it goes back to the checkpoint before that frame and plays the frames since again with what is now known, all at once and unseen: the renderer only keeps what the game itself can see of each frame (a frame it may read back), sound is mixed and dropped, and nothing waits for the clock. Then the game goes on from where it was, on the right course. A player sees, at worst, the other player's car jump a little. If that frame had no safe point, it goes back to the last one before.

- **The window.** A machine never runs more than FRAMES frames past what is in from everyone; past that it waits, as in lockstep. Each frame played again is extra work at once, so a window of 8 to 10 frames is plenty.
- **Once for each picture.** While a machine plays frames again the next reading may come, and show the guess in one of them to be wrong too; when the others steer, it nearly always does. The machine goes back for it with the next picture, not at once. Going back at once would play most of those frames a third time before anything is shown, and meanwhile the reading after it comes. Frames it has not reached yet are played with what has come as it is.
- **The delay still counts.** The input delay (the host's `--input-delay`) is the same for every player, and with rollback it can be small: 2 or 3 frames hide most of a good line, and rollback hides the rest.
- **The end is the same as lockstep.** The readings and the frames they apply to are the same as in lockstep with the same delay, so the game that ends up played is the same, frame for frame; only the guesses on the way differ. A frame is final once every reading for it is in and it was played with them, and only then does its fingerprint go to the host, its line to `KR_STATE_HASHES` and its picture to `--shot`. With `--frames N` a machine waits at frame N until that frame is final. `KR_LOG_INPUT` shows what each frame was first played with: guesses included.
- **Keeping time.** A machine ahead of another guesses more, and further back: the host starts about half the line before a guest (it starts once the guest is in; the guest, once the host's welcome has come). So each machine measures the line from the answers to its own readings (`kr_net_rtt`) and works out how far ahead of the others it is, from the frame of their newest reading, half the line and the time since (`kr_net_ahead`). More than a frame ahead, its frame lasts 3 ms longer, until the others have caught up. Then both guess a little, instead of one a lot. It goes by an average over half a second: on an uneven line a single reading can be a frame or two out, on both sides at once, and then both would slow down for nothing. `KR_LOG_TIME=1` prints how far ahead and the line every 60 frames, and the exit report says how many frames were held back.
- **Late frames are made up for.** A frame that had others to play again may end late. As long as it is less than a whole frame, the next ones wait less until the run is back on time; a run alone gives up anything over 4 ms. Time that one machine gives up is time the others lose too.
- **Pictures come evenly.** The picture of a frame that had others to play again is ready several milliseconds after the rest. Shown as they come, pictures would jerk although every frame is on time. So each one comes as long after its frame's start as the slowest one lately was ready. That costs a millisecond or three on average, and as things calm down it eases off by 3 ms a second.
- **Mixed sessions.** Rollback is each machine's own choice, so one player may use it and another not; the readings and the packets are the same.
- **Trying it on one machine.** `KR_NET_LAG=MS[:JITTER]` holds every packet a machine sends for MS ms and up to JITTER ms more, in the order sent: a long, uneven line between two windows on one machine. `KR_PLAY_SLOW=MS` makes every frame take MS ms longer, played again or not: a slower machine.
- **Trying it on paper.** [`tools/model_rollback.py`](../tools/model_rollback.py) plays two machines by these rules on a made-up clock. Give it a line, a delay and what a frame costs, and it says how smooth the match would be; [speed.md](speed.md#a-smooth-line) has what it found.

When it ends, a run says how many rollbacks it made, how many frames it played again (and at most at once), how many frames waited for the others, what a checkpoint, a rewind and a frame played again took on average, and the longest stall while a machine caught up. How many pictures came late is in the line that [every run](play.md#how-a-run-went) has. Many of them by more than half a frame, in a match that is not loading, is a picture that hesitates: raise the host's `--input-delay`, which takes a frame off every rollback for each frame of delay.

### Captures during rollback

`--shot N=FILE.ppm` counts render requests. A request can update part of a buffer that an earlier request started. Discarding a prediction drops any unsaved image made by the discarded requests. While a capture is outstanding, the player also draws the preceding requests when replaying, so the untouched part of the buffer belongs to the corrected game. After the last image is final, replay goes back to doing only the work the game can observe.

For a timing measurement leave out both `--shot` and `KR_STATE_HASHES`. Rebuilding captures costs GPU time. The player flushes the state file at each confirmed safe point, so a disk stall can delay the next frame. Use the same controller input in a separate run to compare state and images.

## Is this PC quick enough?

What rollback asks of a machine depends on what the others do with their hands. A button held is guessed right nearly every time. A stick that steers moves a little on nearly every frame, so the guess is wrong nearly every frame, and each time the machine goes back as many frames as the line is long beyond the input delay. In 1,200 frames of a Demolition match over 60 to 70 ms each way, a player who pressed buttons cost the other machine 12 to 24 rollbacks, and one who steered all the time 680, three frames each.

`--rollback-check FRAMES` (1 to 30) tries it on one machine, with no one else and no line: after every frame it goes back that many and plays them again, with the readings they had. Play a level for a minute, then quit. The run says at its end what a frame played again took, and how many frames came late. If hardly any did, this machine copes with a line on which every guess goes wrong and that is (FRAMES + the input delay) × 16.7 ms long each way: 5 frames with a delay of 2 are some 115 ms.

It is a check of the game as well. Every 30th frame, the game after going back and playing again has to be what it was before, by the fingerprint online players compare. A native replacement that keeps something outside its save state comes out different; the run then stops with status 5 and says at which frame. Like online play, it goes without memory units.

[speed.md](speed.md) has what a frame costs, where the time goes and what has been done about it.

## Checks

[`tools/test_net.c`](../tools/test_net.c), which [`tests/test_net.py`](../tests/test_net.py) builds and runs, is a standalone UDP loopback check for optional features, including mixed installs, dropped replies and unsupported selections, for the port's number, with a build from before ports on either side, and that more than two players need the same `KR_NET_MACHINE`. Four come one by one there, one of them leaves again, and all four end up with what they have in common. It also has two machines a known number of frames apart and checks that each knows by how much, ahead or behind. Build it with `cc -std=c11 tools/test_net.c runtime/play/kr_net.c -o /tmp/test-net` on Linux and run `timeout 10s /tmp/test-net`. On Windows link with `-lws2_32`.

[`tests/test_pace.c`](../tests/test_pace.c) checks the pace on a made-up clock ([`kr_pace.h`](../runtime/play/kr_pace.h)): frames on time, late and made up for, late and given up, pictures on an even beat, and keeping time over an uneven line.

`tools/test_play.py` plays the [Afterglow scene](preview.md#try-it-without-a-disc) online between two processes on one machine, over UDP to 127.0.0.1:

- A stranger's HELLO with another build gets REFUSED.
- The host presses A at frame 10 and the guest B at frame 20; both machines' games get A on port A at frame 13 and B on port B at frame 23, and nothing else, and the two give the same fingerprints at every frame.
- A guest whose game differs (a test switch writes one byte of RAM at frame 6) is caught at frame 30, on both machines, and both exit with status 5.
- The same presses with `--rollback 8` over a line of 120 to 140 ms each way (`KR_NET_LAG=120:20` on both): some frames are played again, and both machines' fingerprint lines are lockstep's, every one, plus the last frame's. The line was 40 to 60 ms until 21 December; on a machine that took long to draw a frame every reading then came in time, and the check failed for want of a wrong guess.
- The guest opens a menu from frame 20 to 30 while it holds B, in lockstep and with rollback: both games see B let go at frame 23, a press after the menu arrives on time, and the fingerprints agree at every frame.
- Both steer, with a stick that moves at every frame, on machines made 4 ms a frame slower and over a line of 200 to 240 ms each way: nearly every guess is wrong. No picture has more frames played again than the window and the frame itself, and the game ends as in lockstep.
- `--host` with `--memory` is refused.

Alone, `--rollback-check 5` on the same scene gives the fingerprints, the controller readings and the picture that a run without it gives, also across a state saved and loaded on the way; a scene that counts its turns outside its state is stopped at frame 30, the first compared.

[`tests/test_router.py`](../tests/test_router.py) plays routers on 127.0.0.1 and compares what they are asked with the documents: ones that speak each of the three languages, that give another port or a shorter time, that know no hours, that lose a datagram, have two ways out or have given the port to somebody else; ones that refuse, have it switched off and only show the page for their Wi-Fi's button, are silent, have another one behind them or are gone when the port is to be given back; and ones that mean harm, with addresses elsewhere, paths that would end a line, pages without an end, and datagrams that never stop. `KR_ROUTER_AT=ADDRESS:PORT:PORT` names such a router, with its port for PCP and NAT-PMP and the one that is searched. It also compares the router that is found on the machine with what the system's own tools say.

[`tests/test_waiting.c`](../tests/test_waiting.c) draws the waiting page in every state that it can have, more than 300,000, and checks that all of it fits, that no address is on it before somebody wants that, and what each button does. `tools/test_play.py` presses its buttons in a real window with such a router, has a second player paste the copied address, and compares the game after the page with the same one without it.

On a game: OpenDemolition's [online.md](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/online.md).

## Not yet

- **Keeping time more finely.** A machine only slows down, 3 ms a frame, when more than a frame ahead; it never hurries, and the line it measures includes up to a frame of the other side's waiting to send.
- **Joining a game in progress,** by sending the host's state to a newcomer.
- **A way in for everybody else.** Where [the router](#the-router) cannot be asked or has another one behind it, only a relay helps. IPv6, where there is no such router, is not used at all so far.
- **A relay server of the toolkit's own.** `--relay HOST[:PORT] --room CODE` (with `--relay-host` for the host) meets the other player at a relay, and both sides only send outwards, so nobody forwards a port. The relay and a list of open games are OpenMKGold's [`lobby_server.py`](https://github.com/CodaLilitari/OpenMKGold/blob/main/tools/lobby_server.py), on UDP port 7847; a session relayed there [played the same on both sides](https://github.com/CodaLilitari/OpenMKGold/blob/main/docs/online.md). A public one would need somebody to run it.
- **Each player's own view full screen** instead of the split screen: a game's own matter.
