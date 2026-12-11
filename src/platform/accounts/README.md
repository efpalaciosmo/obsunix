# Platform accounts and chat

Signing in to Twitch and YouTube, changing the stream's title (and Twitch's category), and reading
both chats. It implements `obsunix::Accounts` (`include/obsunix/accounts.hpp`) and is independent
of the core: nothing here affects what is captured or sent. Streaming still uses the destination's
stream key.

## Setting up

The repository ships no application credentials. Each user registers their own and pastes them into
**Chat → Accounts and title**.

| Platform | Register | Paste |
| --- | --- | --- |
| Twitch | an application at dev.twitch.tv/console with client type **Public** | Client ID |
| YouTube | in Google Cloud: enable *YouTube Data API v3*, create an OAuth client of type **TVs and Limited Input devices**; add yourself as a test user while the consent screen is in testing | Client ID and client secret |

Facebook is not supported: its live and comment APIs require app review.

## How it works

- **Sign-in** is the OAuth device flow: the studio shows a code and the platform's page. Scopes:
  Twitch `channel:manage:broadcast chat:read`; Google `youtube`.
- **Storage.** Refresh tokens and the Google client secret go to the desktop keyring
  (`org.obsunix.Account`). Client IDs go to `accounts.conf` next to the other settings (mode 0600).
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
