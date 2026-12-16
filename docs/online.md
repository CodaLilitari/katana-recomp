# Online play

Two to four players, each on their own machine, play a game's multiplayer modes over the internet: the same split screen, every player at their own controller. The code is [`kr_net.c`](../runtime/play/kr_net.c), used by the [play front end](play.md); it needs nothing but the operating system's sockets.

## How it works

**Every machine runs the whole game.** A run is a pure function of the disc and the controller readings, frame by frame: time is virtual, and nothing a host does reaches the game except through its controllers and a frame it reads back, which is drawn the same on every machine ([state.md](state.md)). So if every machine gives the game the same readings at the same frames, every machine plays the same game, and only the readings need to travel: six bytes a player a frame.

**Lockstep, with input delay.** At frame F each machine takes its own player's reading and makes it the reading for frame F + delay, and sends it. Frame F starts only once every player's reading for it is in; until then the machine waits, still drawing its window and listening for Esc. With a delay of 3 frames (50 ms at 60 frames a second) a reading has 50 ms to arrive before anyone waits: enough on a local network, and across a city or a country on a good line. The first frames, up to the delay, have no readings to wait for: nothing is pressed.

**One player hosts.** The others send their readings to the host, and the host sends everyone's on to everyone, so only the host needs a port the others can reach. Packets are UDP. Each one carries every reading the other side has not acknowledged yet, and the acknowledgements ride on the packets going the other way, so a lost packet costs only the time to the next one (16 ms), and nothing has to be asked for again. Nothing heard from a player for 15 seconds ends the session.

**Out of step is caught.** Every 30 frames each machine takes the game's fingerprint (`kr_state_hash` of the GAME parts, [state.md](state.md)) and sends it with its readings; the host compares them with its own, and tells everyone the first frame at which two differ. The window says so, and a run that went out of step exits with status 5. It should never happen; when it does, it means something other than the readings reached a game, and `--save-state` on both machines with [`tools/state_diff.py`](state.md#when-two-fingerprints-differ) shows what.

**Rollback, if asked for.** With `--rollback FRAMES` a machine waits for no one: [below](#rollback).

**Who may join.** A guest says which build it runs (a digest of the code's dispatch tables); the host refuses another build, and a guest who comes when every port is taken. Nothing else is checked when joining. The same disc, the same native libraries and the same game options (for OpenDemolition, `SWD_INSTANT_FILES` and the like) are needed too, and the fingerprints catch any difference within 30 frames.

## Playing

```sh
kr_play 1ST_READ.BIN --disc TRACKS --host 7845                 # the host: player one, port A
kr_play 1ST_READ.BIN --disc TRACKS --join 203.0.113.5:7845      # player two, port B
```

`--online-players N` (2 to 4, default 2) and `--input-delay FRAMES` (1 to 30, default 3) go with `--host`; the others learn them when they join. Each machine plays one controller, port A for the host and B, C and D for the others in the order they join, with its own [bindings](input.md): the keyboard, the mouse or a gamepad, as alone. The game starts when everyone is in, from power-on on every machine at once. `--host 0` takes any free port and says which; `--host 127.0.0.1:7845` listens on this machine alone, which is enough to try it with two windows.

- **The host's port** must be reachable: on a home network, forward that UDP port on the router to the host's machine. On one network nothing is needed. A relay server, so that nobody has to forward anything, is planned in its own repository.
- **No memory units** (`--memory`) and no `--load-state` online: every machine has to start the same, and a unit is outside the machine's state. The front end refuses them.
- **F9 does nothing online** (one machine alone cannot go back); F5 still saves.
- **Delay.** If the window often says "waiting for the others", raise `--input-delay` on the host: each frame of delay is 16.7 ms more for a reading to arrive, and that much later between pressing and the game seeing it.

## Rollback

Lockstep makes every frame wait for the latest reading: on a line slower than the delay, the game stutters. With `--rollback FRAMES` (1 to 30) a machine plays each frame at once. A reading of another player that is not in yet is guessed: that player goes on doing what they last did, which is right far more often than not (a stick held, nothing pressed). The machine takes a [rewind checkpoint](state.md#rewinding) at every frame's safe point. When a reading comes in that is not what was guessed, it goes back to the checkpoint before that frame and plays the frames since again with what is now known, all at once and unseen: the renderer only keeps what the game itself can see of each frame (a frame it may read back), sound is mixed and dropped, and nothing waits for the clock. Then the game goes on from where it was, on the right course. A player sees, at worst, the other player's car jump a little.

- **The window.** A machine never runs more than FRAMES frames past what is in from everyone; past that it waits, as in lockstep. Each frame played again is extra work at once, so a window of 8 to 10 frames is plenty.
- **The delay still counts.** The input delay (the host's `--input-delay`) is the same for every player, and with rollback it can be small: 2 or 3 frames hide most of a good line, and rollback hides the rest.
- **The end is the same as lockstep.** The readings and the frames they apply to are the same as in lockstep with the same delay, so the game that ends up played is the same, frame for frame; only the guesses on the way differ. A frame is final once every reading for it is in and it was played with them, and only then does its fingerprint go to the host, its line to `KR_STATE_HASHES` and its picture to `--shot`. With `--frames N` a machine waits at frame N until that frame is final. `KR_LOG_INPUT` shows what each frame was first played with: guesses included.
- **Keeping time.** A machine ahead of another guesses more, and further back: the host starts about half the line before a guest (it starts once the guest is in; the guest, once the host's welcome has come). So each machine measures the line from the answers to its own readings (`kr_net_rtt`) and works out how far ahead of the others it is, from the frame of their newest reading, half the line and the time since (`kr_net_ahead`). More than a frame ahead, its frame lasts 3 ms longer, until the others have caught up. Then both guess a little, instead of one a lot. `KR_LOG_TIME=1` prints how far ahead and the line every 60 frames, and the exit report says how many frames were held back.
- **Mixed sessions.** Rollback is each machine's own choice, so one player may use it and another not; the readings and the packets are the same.
- **Trying it on one machine.** `KR_NET_LAG=MS[:JITTER]` holds every packet a machine sends for MS ms and up to JITTER ms more, in the order sent: a long, uneven line between two windows on one machine.

When it ends, a run says how many rollbacks it made, how many frames it played again (and at most at once), how many frames waited for the others, and what a checkpoint and a rewind took on average.

## Checks

`tools/test_play.py` plays the [Afterglow scene](preview.md#try-it-without-a-disc) online between two processes on one machine, over UDP to 127.0.0.1:

- A stranger's HELLO with another build gets REFUSED.
- The host presses A at frame 10 and the guest B at frame 20; both machines' games get A on port A at frame 13 and B on port B at frame 23, and nothing else, and the two give the same fingerprints at every frame.
- A guest whose game differs (a test switch writes one byte of RAM at frame 6) is caught at frame 30, on both machines, and both exit with status 5.
- The same presses with `--rollback 8` over a line of 40 to 60 ms each way (`KR_NET_LAG=40:20` on both): some frames are played again, and both machines' fingerprint lines are lockstep's, every one, plus the last frame's.
- `--host` with `--memory` is refused.

On a game: OpenDemolition's [online.md](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/online.md).

## Not yet

- **Keeping time more finely.** A machine only slows down, 3 ms a frame, when more than a frame ahead; it never hurries, and the line it measures includes up to a frame of the other side's waiting to send.
- **Joining a game in progress,** by sending the host's state to a newcomer.
- **A relay server** and finding each other without addresses.
- **Each player's own view full screen** instead of the split screen: a game's own matter.
