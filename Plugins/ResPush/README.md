@page respush Readme
@ingroup respush

Sends files to one player's client while they play, through the client's Resman message 0x34 minor 5, which the
stock server never sends. The client writes each file to its `TEMPCLIENT:` folder, where the game can load it at
once (a portrait, an NUI image, a texture), and answers with one status per file.

A file can be sent by NWSync SHA1: a client that already has it in its NWSync store uses that copy, and bytes that
match the SHA1 are kept in its store for later sessions.

## One push at a time

Pushes to one player go out one after another: each waits until the client has answered the one before, or that
one's wait (60 s plus 1 s per 16 KB) has run out. Several large messages queued behind each other to a slow client
broke its network stream in testing; sent one at a time they never did. The functions return the request id at
once; `NWNX_ResPush_GetReply()` gives the answer when it comes.

## Answers

| Status | Meaning |
| :----: | ------- |
| 0      | Written (or taken from the client's NWSync store). |
| 2      | The bytes don't match the SHA1. |
| 3      | Sent by SHA1 with no bytes, and the client doesn't have it. |
| 5      | Removed. |
| -1     | No answer in time, or the player left. |

Only each player's last 32 answers are kept, and none once they leave.

A window that is already open doesn't redraw a file that arrives later; open it after the answer.

## Rules of one player's own

`NWNX_ResPush_PatchRules()` runs one player's client on 2das with some cells changed, so its spellbook can list a spell
at another level than everyone else's. The changed 2da goes over as `rp_<2da>`; an override (minor 1) points the client at
it while it loads its rules again (minor 4) and is then taken off. The client loads its plain rules again whenever it joins,
so set the cells again at each login.
