/* Online play in lockstep (docs/online.md).
 *
 * Every player runs the whole machine. A run is a pure function of the disc and the controller
 * readings frame by frame (docs/state.md), so if every machine gives the game the same readings
 * at the same frames, every machine plays the same game. Each player's own reading for frame F
 * is taken at frame F - delay and sent to the others; a frame starts only once every player's
 * reading for it is in. The delay hides the time the readings take to arrive.
 *
 * One player hosts: the others send to the host, and the host sends everything on to them, so
 * only the host needs a port others can reach. UDP, with each packet carrying every reading the
 * other side has not acknowledged yet, so a lost packet costs nothing but the next one. Every
 * machine sends a fingerprint of the game's state every so often, and the host compares them:
 * a difference means the machines no longer play the same game.
 *
 * No SDL here: the front end supplies its readings and draws the window.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_NET_H
#define KR_NET_H

#include <stddef.h>
#include <stdint.h>

#define KR_NET_PORTS 4
#define KR_NET_DEFAULT_PORT 7845

/* One controller's reading, as kr_maple_set_port takes it. */
typedef struct {
    uint16_t buttons;
    uint8_t x, y, left, right;
} kr_net_pad;

typedef struct kr_net kr_net;

/* Host: listen on UDP port `port` (0 for any) of `address` (NULL for every one of this machine's;
 * 127.0.0.1 for this machine alone) for players - 1 others, with `delay` frames of delay (1 to
 * 30). Join: `address` is HOST or HOST:PORT. `identity` is what the machines must share to play
 * together (the build's code); the host refuses a player with another. NULL on failure, with the
 * reason in error. */
kr_net *kr_net_host(const char *address, unsigned short port, unsigned players, unsigned delay, uint64_t identity,
                    char *error, size_t size);
kr_net *kr_net_join(const char *address, uint64_t identity, char *error, size_t size);

/* Relay / lobby room mode: both host (is_host=1) and guest (is_host=0) register with the UDP
 * relay at `relay_address` (HOST or HOST:PORT) under `room_code`; the relay forwards standard
 * KRNP packets verbatim once paired, enabling play across NAT without port forwarding. */
kr_net *kr_net_relay(const char *relay_address, uint32_t room_code, int is_host, unsigned delay, uint64_t identity,
                     char *error, size_t size);

/* The UDP port a host listens on (the one it was given, or the one the system chose). */
unsigned short kr_net_listening(const kr_net *n);

/* Set game-defined optional feature bits before the first poll. A session
 * has those that everybody offered. Zero until ready. */
void kr_net_offer(kr_net *n, uint8_t features);
uint8_t kr_net_features(const kr_net *n);

/* Which port this machine has (kr_port_revision and KR_SAFE_POINT_RULES), before the first poll; 0 for none. The players
 * may run it if all have the same, which kr_net_same_port says once the session is ready. A
 * build from before ports never has the same. */
void kr_net_offer_port(kr_net *n, uint32_t revision);
int kr_net_same_port(const kr_net *n);

/* What the runtime does that a game can see. It goes up with every change of that, and more than two players can only play
 * together if all have the same. With two, both do as the older one does: kr_net_machine is the lower of the two numbers once
 * the session is ready, and 1 for a build that has none.
 * 2, since 23 December 2026: the game finds the production console's system bus, and with that a fourth controller, and a
 * frame that was drawn in parts is read back whole.
 * 3 uses the frame clock. It has its own game identity even with two players (kr_play.c). */
#ifdef KR_FRAME_CLOCK
#define KR_NET_MACHINE 3u
#else
#define KR_NET_MACHINE 2u
#endif
unsigned kr_net_machine(const kr_net *n);

/* Whether every player has joined. Whoever comes before the last one waits, and until then a guest may not know the number
 * of players and the delay. */
int kr_net_ready(const kr_net *n);
/* How many of the players have come, this one among them, and how many it takes. 0 and 0 for a guest whom the host has not answered. */
void kr_net_who(const kr_net *n, unsigned *here, unsigned *players);
unsigned kr_net_port(const kr_net *n);          /* this machine's controller: 0 is port A */
unsigned kr_net_players(const kr_net *n);
unsigned kr_net_delay(const kr_net *n);

/* This machine's reading for `frame` (frames count from 1; give frame F + delay at frame F). */
void kr_net_local(kr_net *n, uint64_t frame, const kr_net_pad *pad);

/* Every player's reading for `frame`, if all are in: 1 and pads filled, else 0. Frames up to the
 * delay have no readings to wait for: nothing is pressed. */
int kr_net_frame(kr_net *n, uint64_t frame, kr_net_pad pads[KR_NET_PORTS]);

/* For rollback, one player at a time: every reading of `port` is in up to this frame (a port
 * nobody plays: all of them), and its reading for `frame` if it is in and still kept (1). */
uint64_t kr_net_known(const kr_net *n, unsigned port);
int kr_net_reading(const kr_net *n, unsigned port, uint64_t frame, kr_net_pad *pad);

/* Keeping time: the line's length there and back, in ms (0 until it has been measured, from
 * the answers to this machine's readings), and how many frames this machine at `frame` is
 * ahead of the furthest behind of the others, by the frame of their newest reading, half the
 * line and the time since: negative if it is behind them all, 0 while nothing is known. One
 * reading says little, since on an uneven line each comes early or late by a frame or two:
 * take an average. */
unsigned kr_net_rtt(const kr_net *n);
double kr_net_ahead(const kr_net *n, uint64_t frame);

/* Receive, and send what is due, for up to ms milliseconds. 0 when the session is over (a player
 * left, or nothing came for too long): kr_net_status says why. */
int kr_net_poll(kr_net *n, unsigned ms);

/* The game's fingerprint at `frame` (kr_state_hash with KR_STATE_GAME), for the host to compare. */
void kr_net_fingerprint(kr_net *n, uint64_t frame, uint64_t hash);

/* The frame at which the host found two fingerprints different, or 0. */
uint64_t kr_net_desync(const kr_net *n);

/* A line saying how the session stands, for a window title. */
const char *kr_net_status(const kr_net *n);

/* Tell the others this machine is leaving, and close. */
void kr_net_close(kr_net *n);

#endif
