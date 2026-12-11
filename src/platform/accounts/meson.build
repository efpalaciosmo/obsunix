# Twitch and YouTube: sign-in, stream title and chat. HTTPS through libsoup,
# JSON through json-glib, sockets through GIO; all part of the GNOME runtime.
accounts_soup = dependency('libsoup-3.0', required: false)
accounts_json = dependency('json-glib-1.0', required: false)
accounts_gio = dependency('gio-2.0', required: false)

if accounts_soup.found() and accounts_json.found() and accounts_gio.found()
  accounts_deps = [accounts_soup, accounts_json, accounts_gio, dependency('threads')]
  accounts_inc = include_directories('include')
  obsunix_accounts_lib = static_library(
    'obsunix-accounts',
    'irc.cpp',
    'json.cpp',
    'net.cpp',
    'service.cpp',
    include_directories: [obsunix_inc, accounts_inc],
    dependencies: accounts_deps,
  )
  obsunix_accounts_dep = declare_dependency(
    link_with: obsunix_accounts_lib,
    include_directories: [obsunix_inc, accounts_inc],
    dependencies: accounts_deps,
  )
else
  message('libsoup, json-glib or GIO missing: no platform accounts or chat')
endif
