# Fruitcord

<p align="center"><img src="icon.png" width="128" alt="The Fruitcord logo"></p>

An unofficial Discord client for the phone in GTA VI, built as a [FruitBasket](https://github.com/hadobedo/FruitBasket) app
for a jailbroken PS5. It signs in as a Discord bot that you make. On the in-game phone you read the servers the bot
is in, write and reply with the console keyboard, and get a toast in the game when someone writes to the bot or
mentions it or you.

Fruitcord is not made by, endorsed by or connected to Discord Inc.

![Fruitcord's Settings page on the phone in GTA VI](docs/settings.jpg)

## Read this first: it is a bot, not your account

- Fruitcord signs in **as a bot**, through the API Discord gives to programs. It cannot sign in as you. Discord's
  terms do not allow other clients on a person's account, and Discord disables accounts for it. Every request
  Fruitcord makes says `Bot`, so an account's token is refused if someone pastes one.
- What that means on the phone:
  - You see the servers the bot was added to, not all of yours. Adding a bot takes the Manage Server permission
    in that server, or an admin who does it for you.
  - What you write is sent under the bot's name.
  - The Messages tab holds conversations people start with the bot. Your own direct messages are not there.
  - Counts of new messages start when the app starts. Discord keeps no read marks for bots.
- **The bot's token is its login.** Fruitcord keeps it in plain text at `/data/fruitbasket/apps/fruitcord/token.txt`
  on the console, and a jailbroken PS5 usually runs an FTP server with no password. Anyone on your network can
  read that file and act as the bot. Don't use Fruitcord on a network you share with people you don't trust.
- To cut it off: Settings > Sign out in the app deletes the file. Reset Token on the bot's page in the Developer
  Portal makes the old token worthless everywhere.

## What it does

- The bot's servers and their text channels (the ones the bot's roles can see), and conversations with the bot, on
  two tabs
- The newest messages of a channel, older ones a page at a time, any message in full
- Lists show 21 rows at a time. D-pad Left and Right on a row move to the rows before and after
- Write a message, reply to one (PS5 keyboard, 255 characters a message)
- Quick reply: a list of ready lines ("On my way", "Be right back", ...) sent with one press, no keyboard. From a
  message it goes as a reply to it. Your own lines go in `quick.txt` in the app's folder, one a line, up to 21.
- Reactions: React on a message adds one of 21 common emoji. A message's reactions are listed by name with their
  counts, and the message list says how many it has. The bot's role needs Add Reactions.
- Edit and Delete on what the bot sent. Delete asks for a second press.
- View picture: a picture somebody posted, on the phone's screen (256 x 256, the whole picture, JPEG, PNG and the
  first frame of a GIF). It is fetched from Discord's media servers without the bot's token.
- Threads and forum posts that are open, listed under their channel and read and written like one. The bot's role
  needs Send Messages in Threads to write in them.
- Message someone: the last row of a server's channels finds a member by name and opens the conversation with them.
  Discord lets a bot write only to people who share a server with it and allow messages from its members.
- Post as (Settings): your name and picture on what you write in a server, through a webhook the app makes in the
  channel, named Fruitcord. If you gave your user ID when signing in, the name and picture come from your Discord
  profile; otherwise you type a name. Discord marks such posts APP. Replies, photos and direct messages are
  still posted by the bot: a webhook can't reply. The bot's role needs Manage Webhooks.
- Share camera photos (Settings): every photo you take with the game phone's camera posts itself to the channel
  that was open when you switched it on, with a toast when it went out. Photos taken before stay where they are.
- Send newest camera photo: the last photo taken with the game phone's camera app goes to the open channel as a
  file (960 x 536, as the game stores it). Send newest screenshot does the same with the newest PS5 screenshot in
  the media library. One taken in the last two minutes is sent at once. For an older one the status line says how
  old it is, and a second press sends it. The bot's role needs Attach Files.
- Live: new messages appear as they are written, also edits and deletions
- New mentions by server and channel, new messages by conversation, counted since the app started
- A toast in the game for a message to the bot, a mention of the bot, or a mention of you (if you gave your user
  ID when signing in), also with the phone put away. A burst becomes one toast.
- `/toast`: a command the bot gets in its servers. Somebody types `/toast message: get online` in Discord and the
  text shows as a toast in the game, under their name. Only they see the bot's answer.
- The bot's status in Discord reads "Playing GTA VI" while the app is running.

- Voice channels (experimental, see below): the bot joins one, you hear the others through the TV and talk through
  the controller's microphone or a headset

What it doesn't do: your own direct messages and friends list, emoji as pictures (they show as their names or are
left out), archived threads, video and Go Live, calls outside a server, push to talk on a held button (the phone
gives an app no buttons once it is put away), and the bot's status can't say where you are in the game (the phone
tells an app nothing about it).

## Voice (experimental)

A server's voice channels are at the top of its channel list, before the text channels, with how many people are
in each.
Cross on one joins it and opens its page: Mute, the microphone's mode, the soundboard, Leave the channel, and
who is there (Talking, Muted). Circle goes back to the channels, the call goes on; Cross on the channel opens the page
again. The status line shows the channel, how many others are in it and whether the microphone is running. Sound
keeps playing with the phone put away. A toast says who joined or left your channel.

- Mute stops the microphone, and Discord shows the bot as muted.
- Microphone: always open, or "when you speak": then nothing is sent while the microphone is quieter than a set
  loudness, and for a third of a second after. A loud TV still opens it.
- While you are in a call, the lists of servers, conversations and channels begin with a "Voice" row. Cross on
  it goes straight back to the call's page.
- Cross on somebody's name opens their page. Left and Right there make them quieter or louder for you, from 0% to
  200% in steps of 10; Cross on the volume puts it back to 100%. "Mute them for you" stops you hearing them. Nobody
  else in the channel hears a difference, and the choices are kept. "Send a message" opens a direct message from
  the bot to them.
- Soundboard: the server's sounds, then Discord's own. Cross plays one to everybody in the channel. The bot's role
  needs Use Soundboard.
- A voice connection that drops is picked up again: the bot leaves the channel and joins it again, up to five
  times, waiting a little longer each time. Being disconnected by somebody is the end of the call.

- It is the bot that sits in the channel, with your voice. The others see the bot's name.
- The bot's role needs Connect and Speak in that channel.
- Calls are end-to-end encrypted (Discord's DAVE protocol, required for every call since March 2026). Fruitcord
  uses Discord's own library for it.
- The TV's sound reaches the controller's microphone, so the others can hear your game and themselves. A headset
  avoids that.
- The PS5 kills a homebrew program that opens the microphone, because only an app the player started may. So
  Fruitcord opens it from inside the game: about 150 bytes of code in the game's process and one thread that reads
  the microphone. If that goes wrong the game can close. Save before the first time you join. An empty file named
  `nomic` in the app's folder makes Fruitcord listen only and leaves the game alone.
- The capture thread stays in the game until the game closes. If the game itself uses the microphone (its own
  voice chat), one of the two may not get it.

## Needs

- A jailbroken PS5 with an ELF loader on port 9021
- GTA VI and FruitBasket 0.2.9 or newer, running
- The console's date and time set right (certificates are checked; a wrong clock looks like an attack and is refused)
- A Discord bot of your own (next section)

## Make the bot

Do this in a browser, signed in to Discord. It takes a few minutes.

1. Open `https://discord.com/developers/applications` and press New Application. Give it the name the bot should
   have.
2. Open Bot in the left menu. Under Privileged Gateway Intents switch on **Message Content Intent** and save.
   Without it Discord hands a bot empty messages, and Fruitcord tells you so.
3. On the same page press Reset Token and copy the token. Discord shows it once. Treat it like a password.
4. Switch off Public Bot if the page offers it, so nobody else can add your bot to a server.
5. Open OAuth2 > URL Generator. Tick the scope `bot`, then the permissions View Channels, Send Messages and Read
   Message History, Attach Files for photos, and Connect and Speak if you want voice. For the rest: Add Reactions,
   Send Messages in Threads, Manage Webhooks (Post as) and Use Soundboard. Open the address it makes, pick a server
   and authorize. Repeat for each server. A bot that is already in a server gets new permissions through its role
   in Server Settings > Roles.

The bot sees a channel only where its role can. If a channel is missing on the phone, give the bot's role View
Channel there.

## Install

From the phone: open FruitBasket, find Fruitcord and install it.

By hand: download `fruitcord.elf` from this repository's
[releases](../../releases/latest) and send it to the console's ELF loader (port 9021), for example with
FruitBasket's own tool:

    python sdk/tools/send.py <console ip> fruitcord.elf

It installs into `/data/fruitbasket/apps/fruitcord/` and starts. Fruitcord then shows on the phone's home screen.

Up to 1.0 the package was called `discord`. The first start of 1.1 or newer moves your sign-in and settings over from
`/data/fruitbasket/apps/discord/` and removes the old app.

## Sign in

1. On the phone open Fruitcord > Settings. It shows an address like `http://192.168.0.20:8713` and a 4-digit code.
2. Open that address on a phone or PC on the same network, type the code, paste the bot's token, press Sign in.
3. Optional: put your own user ID in the third field, and the phone also tells you when someone mentions you. In
   Discord turn on Developer Mode (Settings > Advanced), then right-click your name and choose Copy User ID.

The page is only up while Settings is on the phone and nobody is signed in. It is plain HTTP, so the token crosses
your home network unencrypted: do this at home, not on shared Wi-Fi.

Without the page: put the token, alone, in a text file named `token.txt` in `/data/fruitbasket/apps/fruitcord/` on the
console (FTP), then press Settings > Check again. Your user ID goes in `you.txt` the same way.

Never paste your own account's token anywhere, here or elsewhere.

## When something is wrong

The status line over the tab bar says what happened. The log is `/data/fruitbasket/apps/fruitcord/fruitcord.log`; it
never holds the token, names or the text of messages.

| It says | What to do |
| --- | --- |
| Discord refused the token | The token is wrong or was reset. Press Reset Token on the bot's page and sign in with the new one. An account's token is always refused. |
| No live updates: open Settings | Message Content Intent is off. Switch it on (Make the bot, step 2), then press Settings > Check again. |
| No connection to Discord | The console is offline, or its date and time are wrong. The app tries again by itself. |
| You can't write here | The bot's role has no Send Messages in that channel (in a thread: Send Messages in Threads, or the thread is locked). |
| The bot may not react here / use the soundboard here / change that message | The bot's role lacks Add Reactions or Use Soundboard there, or the message isn't the bot's. |
| The phone can't show this kind of picture | It is not a JPEG, PNG or GIF, or Discord's media server did not hand it over. |
| Too many requests | Wait a moment. |

The app keeps these files in its folder: `token.txt` (the bot's token), `you.txt` (your user ID, if you gave one),
`dms.txt` (the conversations with the bot it has seen: Discord has no list of them to ask for), `postas.txt` (Post
as: on or off, the name, the picture's address) `share.txt` (where camera photos go) and `volume.txt` (how loud you set people in voice). Sign out deletes these.
`quick.txt` (your quick replies), `gate.txt` (the microphone's mode) and `cmd.txt` (the `/toast` command was
registered for this bot) stay.

The webhook Post as makes stays in the channel when you sign out. Remove it in the channel's settings under
Integrations. The `/toast` command stays with the bot; remove it on the bot's page or leave it, it does nothing
while the app isn't running.

Empty files in the app's folder make it do things once, for testing: `retry` (sign in again), `dump` (write its state
to the log), `toast` (show a test toast), `probe` (log, in numbers, what Discord answers for the first six servers),
`drop` (cut the live connection; it should come back by itself), `sample` (fill the lists with made-up rows, and
again to take them away), `phototest` (log the size and age of the newest camera photo and screenshot, without sending them), `vtest` (check the voice libraries, without Discord or the game), `mictest` (start the
microphone in the game and log how loud three seconds of it are; nothing is recorded), `vleave` (leave the voice
channel).

## Build

Fruitcord builds against the SDK in FruitBasket's source. Clone it next to this folder:

    git clone --branch v0.3.3 https://github.com/hadobedo/FruitBasket

(or point `FRUITBASKET` at a clone somewhere else). Then `build.ps1` (Windows, Docker Desktop) or `make` inside the
image from `Dockerfile`: `make` builds `build/fruitcord.elf`,
`make release` the installer (`make dist` names it `fruitcord.elf`, the file attached to a release), `make test` the PC tests (a fake Discord on 127.0.0.1, no bot needed), `make live` the
checks against Discord's real servers that need no token (TLS and certificates).

Voice needs libraries that are not in this repository. `tools/voice-libs.sh` fetches and builds them (for the PS5 and
for the PC tests) into `build/voice/`; `make` runs it when they are missing. It takes a while the first time.

## Credits

Fruitcord is made by [rigid94](https://github.com/rigid94).

## Licenses

Fruitcord is GPLv3 like FruitBasket ([LICENSE](LICENSE)). It carries BearSSL (MIT, `vendor/bearssl/LICENSE.txt`) for TLS and
stb_image (public domain or MIT, `vendor/stb/stb_image.h`) to decode pictures. The voice
build links Discord's libdave (MIT), mlspp (BSD 2-Clause), OpenSSL's libcrypto (Apache 2.0), nlohmann/json (MIT) and
Opus (BSD 3-Clause), fetched from their own repositories at build time.
