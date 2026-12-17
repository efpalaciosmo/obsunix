# Platform accounts and chat

Signing in to Twitch and YouTube, changing the stream's title (and Twitch's category), reading
both chats, and setting up YouTube broadcasts. It implements `obsunix::Accounts`
(`include/obsunix/accounts.hpp`) and is independent of the core: the studio is what hands a
platform's stream key to a destination. Twitch streaming still uses a pasted stream key.

## Setting up

The repository ships no application credentials. Each user registers their own and pastes them into
**Chat → Accounts and title**.

| Platform | Register | Paste |
| --- | --- | --- |
| Twitch | an application at dev.twitch.tv/console with client type **Public** | Client ID |
| YouTube | in Google Cloud: enable *YouTube Data API v3*, create an OAuth client of type **TVs and Limited Input devices**; add yourself as a test user while the consent screen is in testing | Client ID and client secret |

For YouTube the channel also needs live streaming enabled (YouTube can take a day to turn it on the
first time). Setting the consent screen to **In production** avoids signing in again every week;
Google only allows that once its Branding page is complete, and then shows an "unverified app"
warning at sign-in.

Facebook is not supported: its live and comment APIs require app review.

## Going live on YouTube

1. **Sign in with Google.** The studio gets the stream key of its own reusable stream (named
   `OBSUnix`, created the first time) and adds the **YouTube account** destination. For an earlier
   sign-in there is an **Add YouTube destination** button.
2. **Start broadcast.** Review the title, optional description and who can watch. OBSUnix starts
   with **Unlisted** and remembers the last confirmed choices. **Cancel** discards your edits.
   Enter adds a line in the description. Tab moves between controls. The
   [YouTube broadcast fields](https://developers.google.com/youtube/data/reference/rest/v3/liveBroadcasts)
   allow 100 characters for the title and 5,000 for the description.
3. **Go live.** OBSUnix prepares the event and waits for YouTube to confirm its visibility before
   starting the outputs. The event starts when video arrives and ends when it stops. Chat opens
   automatically. The existing audience setting remains *not made for kids*.

- Broadcasts are created with **ultra-low latency** (viewers usually under 5 s behind, with less
  buffer against a bad connection). Left unset, YouTube uses normal latency.
- A matching event on the OBSUnix stream can be reused. On retry, OBSUnix can update an upcoming
  event it created in the current session while preserving the scheduled start and stream binding.
  A conflicting live event or another prepared event with different settings requires review in
  YouTube Studio. Events bound to other streams are left alone.
- The destination is recognized by its name. Renamed, it is an ordinary destination.
- If the connection stays down long enough for YouTube to end the broadcast, stop and start again:
  an automatic reconnection does not create a new one.
- Setting up a broadcast costs about 100 quota units, and creating the stream 50 once.

## How it works

- **Sign-in** is the OAuth device flow: the studio shows a code and the platform's page. Scopes:
  Twitch `channel:manage:broadcast chat:read`; Google `youtube`.
- **Storage.** Refresh tokens and the Google client secret go to the desktop keyring
  (`org.obsunix.Account`). Client IDs and the YouTube title, description and visibility go to `accounts.conf` next
  to the other settings (mode 0600). The YouTube stream key is stored like any destination's.
  Access tokens stay in memory. Without a keyring a sign-in lasts until the studio closes. **Sign
  out** revokes and erases the token; the client secret is kept.
- **Lifetimes set by the platforms.** Twitch refresh tokens of public applications work once and
  expire after 30 days. A Google application whose consent screen is still "testing" gets refresh
  tokens that expire after 7 days.
- **Twitch chat** is IRC over TLS (`irc.chat.twitch.tv:6697`), signed in, joined to your own
  channel. It reconnects with a growing delay and honors message deletions, timeouts and bans.
- **YouTube chat** is polled only while its switch is on, no faster than every 10 s. Each read costs
  5 of the 10,000 units a Google project gets per day, so about 5 hours of chat per day. When the
  quota runs out the studio says so and stops.
- **Chat text is untrusted**: invalid UTF-8, control characters and bidirectional overrides are
  dropped, lengths are bounded, and 200 messages are kept. It is only drawn as text.
- **Threads.** One per platform holds that platform's state; Twitch chat adds one on its socket.
  Every `Accounts` method returns at once.

## Build and test

`libsoup-3.0`, `json-glib-1.0` and `gio-2.0`, all in the GNOME runtime. Without them the studio has
no Chat tab.

```sh
packaging/flatpak/dev.sh test --suite accounts
```

Tests use scripted platforms and loopback sockets. **Not verified:** anything against the real
Twitch or Google services (it needs your credentials), including the keyring round trip of these
secrets. Check it with the desktop steps in `src/app/README.md`.
