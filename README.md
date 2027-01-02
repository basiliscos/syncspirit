# syncspirit

Sites:
[github](https://github.com/basiliscos/syncspirit),
[sourcecraft](https://sourcecraft.dev/the-dmol/syncspirit)

[![Featured on LinuxLinks](https://www.linuxlinks.com/badges/linuxlinks-badge-white.png)](https://www.linuxlinks.com/)

`syncspirit` is a continuous file synchronization program, which synchronizes files between devices.
It is built using the C++ [rotor](https://github.com/basiliscos/cpp-rotor) actor framework. It implements
the [BEP-protocol](https://docs.syncthing.net/specs/bep-v1.html) for files synchronization, or, 
simplistically speaking, it is a [syncthing](https://syncthing.net)-compatible synchronization
program at protocol level, which uses the [syncthing](https://syncthing.net) infrastructure (for global discovery
and relaying).

Despite being functional, `syncspirit` is less feature-rich than [syncthing](https://syncthing.net)
and is still in heavy development

# front-ends (aka UIs)

![overview](docs/fltk-overview.gif)

- [fltk](https://www.fltk.org/)-based gui [app](docs/ui-fltk.md)

- headless [daemon](docs/ui-daemon.md)

All front-ends share the same configuration and database when running on same host.

# status

- [x] full-powered files synchronization (aka send and receive)

- [x] [global peer discovery](https://docs.syncthing.net/specs/globaldisco-v3.html)

- [x] [local (LAN) peer discovery](https://docs.syncthing.net/specs/localdisco-v4.html)

- [x] upnp & nat passthough

- [x] certificates generation

- [x] relay transport

- [x] conflict resolution

- [x] incoming and outcoming messages (de)compression using lz4

- [x] introducer support

- [x] send only/receive only dirs

- [x] realtime file changes watching (inotify/kqueue/ReadReadDirectoryChangesW)

- [x] ignoring pattern files

# missing features

This list is probably incomplete. Here are the most important changes:

- [ ] [QUIC transport](https://en.wikipedia.org/wiki/QUIC)

- [ ] [untrusted devices encryption](https://docs.syncthing.net/specs/untrusted.html)

# differences from syncthing

- ☑ it is interoperable with syncthing at the protocol level (BEP)
- ☑ much faster downloading speed (up to 14 times in my own measurement, localhost,
linux sources folder tree, ~94k files, 1.4Gb) for large amounts of files; for
large files there is  no difference as the network bandwidth is limiting factor
- ☑ support of a different set of platforms, namely legacy platforms, starting from
windows xp (syncthing v1.24+ requires windows 10+)
- ☑ native desktop application, not web-app frontend as in syncthing (can be
enhanced with third-party native wrappers)
- ☐ no fsync after writing: on power loss, recently synced files may be incomplete
- ☐ no commercial support
- ☐ no Android/iOS ports
- ☐ no QUIC transport
- ☐ no untrusted device encryption
- ☐ no file versioning
- ☐ no web UI and related features like LDAP authentication
- ☐ no prometheus-like metrics
- ☐ no bandwidth limits
- ☐ no REST API

# design and ideas

[syncthing](https://syncthing.net) is implemented using [go](https://go.dev/) programming
language, which is a good fit for services. As a result, [syncthing](https://syncthing.net)
itself is written as a web-service, which exposes a REST-API for clients. So, yes, the end-user
software should also have a front-end, which is usually web-browser (or embeds web-browser),
which is written in different programming language (e.g. javascript or java).

I feel myself a bit uneasy with that design; maybe it's my personal nostalgia, but I like
the good old programs, where everything is "in memory" of one program. They are fast, 
ecological, secure, manageable, have lower CPU and memory pressures.

The [actor model](https://en.wikipedia.org/wiki/Actor_model), blurs the boundaries between
classical desktop and client-server application models. I think, 
[rotor](https://github.com/basiliscos/cpp-rotor) makes it possible to have (and embed) some 
"core" into multiple different user interfaces (GUIs). 

Currently, syncspirit has only a "daemon-ui", i.e. a simple non-interactive application,
which shows a synchronization log, and the only possibility is just to stop it. However, as soon
as the "core" is complete, there are plans to develop multiple `syncspirit` UIs:
[wx-widgets](https://www.wxwidgets.org/), qt, gtk, maybe native, maybe even native mobile UIs...

Another major idea is scripting support: it should be possible to expose the "core" to lua 
scripts, and have some user-defined actions like synchronizing files with external folders including
flash-sticks, user-defined files ordering and filtering for synchronization, maybe even selective
sync, like in [resilio](https://www.resilio.com/). This, however, still needs to be researched,
after the core completion.

# platforms

- linux
- windows
- mac os x

# changes

## 0.4.10 (xx-xxx-202x)
- [core, bugfix] fix http actor crash (timer trigger upon reading reply)
- [core, bugfix] close opened files when peer disconnects
- [core, bugfix] fix possible crash upon already finalized file usage
- [core, win32, linux] handle OS buffer overflow
- [core, win32, bugfix] prevent buffer overflow and live-lock in watcher
- [core, win32, bugfix] more save events iteration
- [core, win32, bugfix] more safe dir unwatching finishing
- [core, win32, bugfix] more strict check of win32 filenames
- [core, win64, bugfix] fix utf8 / long filename usages
- [core, win32, bugfix] fix rename file usage if target file already exists
- [core, win32, bugfix] fix scanning result for 4+ GB files
- [core, win32, bugfix] workaround for buggy '_wstat64' function
- [core, win32, bugfix] allow to sync 2G+ GB files on win32

## 0.4.9 (19-Dec-2026)
 - [core, bugfix] more reliable large files download resuming
 - [core, bugfix] avoid ping flood
 - [core, bugfix] allow to use FAT filesystems on non-windows platform
 - [fltk, bugfix, macos] more correct app quit interception
 - [fltk, ux] select tree node upon focus change via keyboard
 - [fltk, win32] use fallback symbols which are n/a for XP

## 0.4.8 (18-Nov-2026)
 - [core, bugfix] requeue downloading of postponed files with duplicate blocks
 - [core, bugfix] respond to ping activity and prevent peer connection close
 - [core, bugfix] rm local file if peer side already deleted it and has more
   recent version
 - [core, fs] improve FAT32 filesystems support
 - [core, fs, bugfix] do not report errors upon successful metadata update
 - [core, bugfix] fix app crash caused by race condition
 - [core, bugfix] path `contains()` method now works correctly
 - [core, win32, apple, bugfix] allow app restart
 - [core, mdbx] log only warn-related information into console
 - [core, mdbx] upgrade to v0.14.4

## 0.4.7 (27-Sep-2026)
 - [core, bugfix] allow to specify custom dns servers
 - [core, fix] do not crash upon dns server unavailability
 - [fltk, bugfix] dynamically update max sequence number

## 0.4.6 (26-Sep-2026)
 - [core, fltk] intoduce patterns (using Perl-compatible regular expressions)
   to accept or ignore local files addition into cluster
 - [core] add start offline option
 - [fltk, win32, os x] add system tray icon
 - [fltk] use menu instead of toolbar
 - [fltk] add options to display `folder_id` and `device_id` in tree id
 - [core] introduce services layer (allow stop/start/restart of networking)
 - [core] dns resolver actor: randomly choose ip address of resolver server
 - [core, fix] more reliably connect to relays.syncthing.net
 - [core, win32, bugfix] use utf8 for displaying error messages
 - [core, win32, bugfix] allow to use long file paths (260+ symbols)
 - [core, win32, bugfix] allow to use long and wide paths for certificates

## 0.4.5 (31-May-2026)
 - [core] monitor in realtime changes on filesystem (on watched folders)
 - [core] allow partial directory rescan
 - [core] do not accept files with non-valid utf8 filenames
 - [win32] write simple dump on crash
 - [ci/cd] use https://sourcecraft.dev/ infrastructure for building
 - [cmake] optionalize fltk-frontend building
 - [core, bugfix] fix crash upon incorrect statistics calculation
 - [core, bugfix] implement more robost startup
 - [core, bugfix] make duplicated blocks cloning more reliable
 - [test] add intergrational tests

## 0.4.4 (08-Jan-2026)
 - [fltk] allow to regenereate certificate/key pair and soft restart
 - [core] reduce memory consumption to ~30%
 - [core] do not consume CPU when idle
 - [core] govern file system operations (scan, read, write, delete etc.) from
control thread
 - [core, bugfix] use system/default ssl root CAs to connect to syncthing infrastructure
(might require to delete configuration from previous installation).
 - [fltk, bugfix] fogetting to insert deleted folder into pending list

## 0.4.3 (04-Oct-2025)
 - [core] fix compatibility with syncthing v2.0 (i.e. tolerate directory with 
         non-zero size and without blocks)
 - [core] allow to specify root certificate authority to use in all tls/ssl connections,
         see [faq](faq.md), mostly actual for Windows XP with expired system certificates
 - [core] allow to load huge databses and interrupt loading porgress
 - [core] reduce memory consumption by model (~ 44%)
 - [core] use in-depth scan order instead of in-breadth
 - [core, win32] fix negative serial number in generated ssl-certificates
 - [core, fltk] more correctly display file scanning progress
 - [core, bugfix] make successful upnp port unmapping upon shutdown
 - [fltk] deactivate currently selected log level button

## 0.4.2 (22-Aug-2025)
 - [core, bugfix] (#8) crash on set peer static ip address
 - [fltk, deploy] ship libstd++.so to support wider linux platforms
 - [daemon, deploy] make AppImage (with shipped libstd++.so)

## 0.4.1 (05-Aug-2025)
 - [core, fltk] support merged cluster folder model
 - [core] possibility to import directories outside of syncthing, including
         partial import, see [faq](faq.md)
 - [core] performance improvents, up to 5 times on a smaller files
 - [core] fix compatibility with global discovery [v3 protocol](https://docs.syncthing.net/specs/globaldisco-v3.html)
 - [core] support `folder_type` folder setting (send only, receive only, send & receive)
 - [core] support `pull_older` folder setting (alphabetic, by size, by modification date)
 - [core, bep] support `disable_temp_indixes` (hardcoded to `1` for atm)
 - [core, bep] support `ignore_permissions` folder flag, `permissions` and `no_permissions`
               file flag
 - [core, bep] support `ignore_deletes` folder flag
 - [core, bep] support device `auto-accept` folder flag
 - [core, bep] support device `introducer` and `skip_introduction_removals` markers
 - [core, bep] support outgoing messages to be compressed using lz4
 - [core] syncrhonize threads/app startup
 - [impl] degoogle: use [protopuf](https://github.com/PragmaTwice/protopuf) instead of protobuf

## 0.4.0 (22-Feb-2025)
 - [feature] new [fltk-fronted](docs/ui-fltk.md)
 - major app refactoring
 
## 0.3.3 (12-May-2024)
- [bugfix, win32] governor actor, fix parsing folder path

## 0.3.2 (11-May-2024)
- [bugfix] folder scan isn't triggered on startup

## 0.3.1 (23-Apr-2024)
- [feature] added `syncspirit` binary fow windows xp
- [build, docs] improved build documentation

## 0.3.0 (14-Apr-2024)
- [feature] implemented complete files synchronization
- [feature] added local files watcher and updates streamer
- [build] switched from git submodules to [conan2](https://conan.io)
- [win32] better platform support


## 0.2.0 (22-May-2022)
- [feature] implement [relay transport](https://docs.syncthing.net/specs/relay-v1.html),
the relay is randomly chosen from the public relays [pool](https://relays.syncthing.net/endpoint)
- [feature] output binary is compressed via [upx](https://upx.github.io)
- [feature] small optimization, use thread less in overall program
- [bugfix] sometimes fs::scan_actor request timeout occurs, which is fatal
- [bugfix] global discovery sometimes skipped announcements

## 0.1.0 (18-Arp-2022)
 - initial release

# run (headless daemon)

    syncspirit-daemon --log_level debug \
        --config_dir=/tmp/my_dir \
        --command add_peer:peer_label:KUEQE66-JJ7P6AD-BEHD4ZW-GPBNW6Q-Y4C3K4Y-X44WJWZ-DVPIDXS-UDRJMA7 \
        --command add_folder:label=my_label:id=nagkw-srrjz:path=/tmp/my_dir/data \
        --command share:folder=my_label:device=KUEQE66 \
        --command inactivate:120

the output should be like

[![asciicast](https://asciinema.org/a/746301.svg)](https://asciinema.org/a/746301)

i.e. it records some peer, adds a folder, then shares the folder with the peer device, connects to
the peer and downloads all files into `/tmp/my_dir/data` . The peer device currently can only be
[syncthing](https://syncthing.net). Then `syncspirit` either exits after 2 minutes of inactivity
or when you press `ctrl+c`. The output is successful, because I previously authorized this device
with the [syncthing](https://syncthing.net) web interface, and shared the folder with this device
(`syncspirit`).

I also assume some familiarity with [syncthing](https://syncthing.net), so you should understand
what's going on here.

For more details see [ui-daemon](docs/ui-daemon.md) docs and [configuration](docs/config.md) docs.

# building from source

[see](docs/building.md)

# license

This software is licensed under the [GPLv3 license](https://www.gnu.org/licenses/gpl-3.0.en.html).

    Copyright (C) 2019-2022 Ivan Baidakou (aka basiliscos)

    This file is part of syncspirit.

    syncspirit is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    syncspirit is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with syncspirit.  If not, see <http://www.gnu.org/licenses/>.

[![GPL3 Logo](https://www.gnu.org/graphics/gplv3-127x51.png)](https://www.gnu.org/licenses/gpl-3.0.en.html)
