#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
"""
Mock go-librespot API server for developing ZeroSpot without a Spotify
account or a Cardputer. Implements the subset of the go-librespot REST API
(api-spec.yml at the pinned commit) that ZeroSpot uses, with fake data.

    python3 tools/mock_engine.py --port 3678 [--start-state pairing|ready|offline]

Extra endpoints for tests:
    POST /mock/approve       finish the device pairing flow
    POST /mock/state         {"state": "pairing"|"ready"|"logging_in"}
    POST /mock/search        {"enabled": false} to answer /search with 404
    POST /mock/soloist       {"logged_in": true} link the mock Soloist
    GET  /api/get, /api/search   mock LRCLIB lyrics (made up), for ZEROSPOT_LYRICS_URL

With --soloist-port N it also runs a mock Spotify Soloist WebSocket API
(developer.spotify.com/documentation/soloist/reference/websocket-api).
"""
import argparse
import json
import os
import random
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

ARTISTS = ["Nova Lines", "The Paper Kites Club", "Mira Soleil", "Low Orbit", "Kaito Mori",
           "Velvet Static", "Juniper & Ash", "Neon Harbor"]
WORDS = ["Midnight", "Glass", "Echoes", "Satellite", "Golden", "Hours", "Paper", "Ocean",
         "Signal", "Wander", "Static", "Bloom", "Northern", "Lights", "Gravity", "Run"]


def fake_id(seed):
    random.seed(seed)
    alphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
    return "".join(random.choice(alphabet) for _ in range(22))


def make_track(i, album_name=None, album_uri=None):
    random.seed(1000 + i)
    name = " ".join(random.sample(WORDS, random.choice([1, 2, 2, 3])))
    if i % 17 == 5:
        name = "夜に駆ける (Night Run)"
    artist = random.choice(ARTISTS)
    album = album_name or ("%s %s" % (random.choice(WORDS), random.choice(["EP", "Sessions", "Vol. 2", ""]))).strip()
    return {
        "uri": "spotify:track:" + fake_id("t%d" % i),
        "name": name,
        "artist_names": [artist] + ([a for a in [random.choice(ARTISTS)] if a != artist] if i % 4 == 0 else []),
        "artist_uris": ["spotify:artist:" + fake_id(artist)],
        "album_name": album,
        "album_uri": album_uri or "spotify:album:" + fake_id(album),
        "album_cover_url": mock_cover(album),
        "position": 0,
        "duration": 150000 + (i * 7919) % 120000,
        "release_date": "2024-05-01",
        "track_number": 1 + i % 12,
        "disc_number": 1,
        "format": "OGG_VORBIS_160", "codec": "vorbis", "bitrate": 160,
        "sample_rate": 44100, "bit_depth": None,
    }


PLAYLISTS = [
    ("Daily Mix 1", "spotify", 50, []),
    ("Discover Weekly", "spotify", 30, []),
    ("Road Trip", "me", 84, []),
    ("Lo-fi Focus", "me", 212, ["Chill"]),
    ("Rainy Sundays", "me", 41, ["Chill"]),
    ("Gym Rotation", "me", 63, []),
    ("Release Radar", "spotify", 30, []),
    ("Throwbacks 2010s", "friend42", 120, []),
    ("Coding Flow", "me", 96, ["Work"]),
    ("Late Night Jazz", "spotify", 75, []),
    ("Indie Gems", "me", 58, []),
    ("Acoustic Mornings", "me", 37, []),
]

CONTEXTS = {}  # uri -> list of tracks
SEARCHED = {}  # uri -> track returned by a search


def context_for(uri):
    if uri not in CONTEXTS:
        random.seed(uri)
        n = 25
        for name, owner, length, folder in PLAYLISTS:
            if fake_id("p" + name) in uri:
                n = min(length, 120)
        base = random.randint(0, 5000)
        CONTEXTS[uri] = [make_track(base + k) for k in range(n)]
    return CONTEXTS[uri]


class State:
    def __init__(self, start):
        self.lock = threading.Lock()
        self.playlist_songs = {}  # playlist uri -> set of track uris (add_tracks mock)
        self.mode = start  # pairing | logging_in | ready
        self.paused = True
        self.stopped = True
        self.volume = 62
        self.shuffle = False
        self.repeat_context = False
        self.repeat_track = False
        self.context_uri = None
        self.context_name = None
        self.order = []
        self.index = 0
        self.position = 0
        self.started_at = None
        self.queue = []
        self.liked = set()
        self.pair_expires = time.time() + 600
        self.ctx_ready_at = {}
        self.autoplay_asked, self.autoplay_status, self.autoplay_count, self.autoplay_delay = [], 200, 10, 0

    def current(self):
        if not self.order:
            return None
        return self.order[self.index]

    def pos(self):
        if self.paused or self.started_at is None:
            return self.position
        return self.position + int((time.time() - self.started_at) * 1000)

    def set_paused(self, paused):
        self.position = self.pos()
        self.paused = paused
        self.started_at = None if paused else time.time()

    def load(self, tracks, idx, ctx_uri, ctx_name):
        self.order = list(tracks)
        self.index = idx
        self.context_uri = ctx_uri
        self.context_name = ctx_name
        self.position = 0
        self.stopped = False
        self.set_paused(False)

    def advance(self, step):
        if self.queue and step > 0:
            t = self.queue.pop(0)
            self.order.insert(self.index + 1, t)
        self.index = max(0, min(len(self.order) - 1, self.index + step))
        self.position = 0
        self.started_at = None if self.paused else time.time()


ST = None


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        if ARGS.verbose:
            super().log_message(fmt, *args)

    def send_json(self, code, obj=None, headers=None):
        body = b"" if obj is None else json.dumps(obj).encode()
        self.send_response(code)
        if obj is not None:
            self.send_header("Content-Type", "application/json")
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        if body:
            self.wfile.write(body)

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        if n <= 0:
            return {}
        try:
            return json.loads(self.rfile.read(n) or b"{}")
        except ValueError:
            return {}

    def page(self, items, q):
        offset = int(q.get("offset", ["0"])[0])
        limit = int(q.get("limit", ["50"])[0])
        return {"total": len(items), "offset": offset, "limit": limit, "items": items[offset:offset + limit]}

    # ------------------------------------------------------------------
    def mock_lyrics(self, path, q):
        """Mock LRCLIB (lrclib.net) with made-up lyrics: titles starting with
        "Paper" only have plain lyrics via /api/search, "Ocean" has none."""
        title = (q.get("track_name") or [""])[0]
        duration = int((q.get("duration") or ["200"])[0] or 200)
        rnd = random.Random(title)
        def line():
            return " ".join(rnd.choice(WORDS).lower() for _ in range(rnd.randint(3, 7))).capitalize()
        if title.startswith("Ocean"):
            return self.send_json(404, {"message": "Failed to find specified track"})
        if title.startswith("Paper"):
            if path == "/api/get":
                return self.send_json(404, {"message": "Failed to find specified track"})
            plain = "\n".join(line() if i % 5 != 4 else "" for i in range(24))
            return self.send_json(200, [{"trackName": title, "duration": duration, "instrumental": False,
                                         "plainLyrics": plain, "syncedLyrics": None}])
        synced = "[ar:Mock]\n" + "\n".join("[%02d:%05.2f] %s" % (t // 60, t % 60, line() if i % 6 != 5 else "")
                                            for i, t in enumerate(range(2, duration, 4)))
        record = {"trackName": title, "duration": duration, "instrumental": False,
                  "plainLyrics": None, "syncedLyrics": synced}
        return self.send_json(200, record if path == "/api/get" else [record])

    def do_GET(self):
        u = urlparse(self.path)
        q = parse_qs(u.query)
        p = u.path
        with ST.lock:
            ready = ST.mode == "ready"
            if p == "/":
                return self.send_json(200, {"playback_ready": True})
            if p == "/mock/soloist/now":  # tests: what the mock Soloist plays
                with SOLOIST.lock:
                    cur = SOLOIST.cur()
                    return self.send_json(200, {"uri": cur["uri"] if cur else "", "status": SOLOIST.status,
                                                "queue": [t["uri"] for t in SOLOIST.queue],
                                                "upcoming": [t["uri"] for t in SOLOIST.order[SOLOIST.index + 1:]],
                                                "position_ms": SOLOIST.pos()})
            if p in ("/api/get", "/api/search"):
                return self.mock_lyrics(p, q)
            if p == "/auth/code":
                if ST.mode == "pairing":
                    return self.send_json(200, {"url": "https://www.spotify.com/pair?code=ZQ7K-4MPB",
                                                "code": "ZQ7K-4MPB",
                                                "expires_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(ST.pair_expires))})
                return self.send_json(204)
            if not ready:
                return self.send_json(204)
            if p == "/status":
                cur = ST.current()
                track = None
                if cur:
                    track = dict(cur)
                    track["position"] = min(ST.pos(), cur["duration"])
                    if ST.pos() >= cur["duration"] and not ST.paused:
                        ST.advance(1)
                nxt = ST.order[ST.index + 1] if cur and ST.index + 1 < len(ST.order) else None
                return self.send_json(200, {
                    "username": "cardputer_fan", "device_id": "abc", "device_type": "COMPUTER",
                    "device_name": "Cardputer Zero", "play_origin": "go-librespot", "play_origin_device_id": None,
                    "context_uri": ST.context_uri, "context_name": ST.context_name,
                    "stopped": ST.stopped, "paused": ST.paused, "buffering": False,
                    "volume": ST.volume, "volume_steps": 100,
                    "repeat_context": ST.repeat_context, "repeat_track": ST.repeat_track,
                    "shuffle_context": ST.shuffle, "track": track, "next_track": nxt})
            if p == "/library/playlists/contains":
                plist = (q.get("playlist_uri") or [""])[0]
                uris = ",".join(q.get("uris") or []).split(",")
                held = ST.playlist_songs.get(plist, set())
                return self.send_json(200, {"items": [{"uri": u, "contained": u in held} for u in uris if u]})
            if p == "/library/playlists":
                items = [{"uri": "spotify:playlist:" + fake_id("p" + n), "name": n, "description": "",
                          "owner_username": o, "length": l, "image_url": None, "collaborative": False,
                          "can_edit": o == "me", "folder": f} for n, o, l, f in PLAYLISTS]
                return self.send_json(200, self.page(items, q))
            if p == "/library/albums":
                items = [{"uri": "spotify:album:" + fake_id("a%d" % i),
                          "name": "%s %s" % (WORDS[i % 16], ["EP", "Sessions", "Live", "Deluxe"][i % 4]),
                          "artist_names": [ARTISTS[i % 8]], "year": 2014 + i % 11, "image_url": None}
                         for i in range(14)]
                return self.send_json(200, self.page(items, q))
            if p == "/library/artists":
                items = [{"uri": "spotify:artist:" + fake_id(a), "name": a, "image_url": None} for a in ARTISTS]
                return self.send_json(200, self.page(items, q))
            if p == "/context/autoplay":  # ZeroSpot's engine patch 0002
                ctx, recent = q.get("context_uri", [""])[0], q.get("recent", [""])[0].split(",")
                if len(recent) > 50 or any(not u.startswith("spotify:track:") for u in recent):
                    return self.send_json(400)
                ST.autoplay_asked.append({"context_uri": ctx, "recent": recent})
                if ST.autoplay_delay:
                    ST.lock.release()  # a slow answer doesn't hold up the rest
                    time.sleep(ST.autoplay_delay)
                    ST.lock.acquire()
                if ST.autoplay_status != 200:
                    return self.send_json(ST.autoplay_status)
                n = len(ST.autoplay_asked)
                tracks = [make_track(20000 + n * 100 + k) for k in range(ST.autoplay_count)]
                SEARCHED.update((t["uri"], t) for t in tracks)
                return self.send_json(200, {"uri": "spotify:station:x", "source": "autoplay", "ready": True,
                                            "length": len(tracks), "cached": len(tracks),
                                            "tracks": [{"uri": t["uri"], "track": t} for t in tracks]})
            if p == "/mock/autoplay":  # tests: what was asked for
                return self.send_json(200, {"asked": ST.autoplay_asked})
            if p == "/context/tracks":
                uri = q.get("uri", [""])[0]
                if not uri:
                    return self.send_json(400)
                lookup = "spotify:collection:tracks" if "collection" in uri else uri
                first = ST.ctx_ready_at.setdefault(lookup, time.time() + 0.6)
                if time.time() < first:
                    return self.send_json(200, {"uri": uri, "ready": False, "length": 0, "cached": 0, "tracks": []})
                tracks = context_for(lookup)
                return self.send_json(200, {"uri": uri, "ready": True, "length": len(tracks),
                                            "cached": len(tracks),
                                            "tracks": [{"uri": t["uri"], "track": t} for t in tracks]})
            if p.startswith("/search/"):
                if ARGS.search_disabled:
                    return self.send_json(404)
                kind = p.split("/")[2]
                term = q.get("q", [""])[0].strip()
                if not term:
                    return self.send_json(400)
                random.seed(term + kind)
                if kind == "tracks":
                    items = []
                    # Like Spotify: a catalog song named "<title> <artist>" comes first.
                    for i in range(2000):
                        c = make_track(i)
                        if term.lower() == (c["name"] + " " + c["artist_names"][0]).lower():
                            items.append({key: c[key] for key in ("uri", "name", "artist_names", "artist_uris",
                                                                  "album_name", "album_uri", "album_cover_url",
                                                                  "duration")})
                            break
                    random.seed(term + kind)
                    for k in range(30 - len(items)):
                        t = make_track(random.randint(0, 9999))
                        if k < 3:
                            t["name"] = term.title() + ("" if k == 0 else " (Remix)" if k == 1 else " - Live")
                        SEARCHED[t["uri"]] = t
                        items.append({key: t[key] for key in ("uri", "name", "artist_names", "artist_uris",
                                                              "album_name", "album_uri", "album_cover_url", "duration")})
                elif kind == "albums":
                    items = [{"uri": "spotify:album:" + fake_id(term + str(k)), "name": term.title() + " " + w,
                              "artist_names": [random.choice(ARTISTS)], "year": 2000 + k, "image_url": None}
                             for k, w in enumerate(["", "EP", "(Deluxe)", "Live", "Sessions"])]
                elif kind == "artists":
                    # Like Spotify: an artist with exactly that name comes first.
                    exact = [a for a in ARTISTS if a.lower() == term.lower()]
                    others = [a for a in random.sample(ARTISTS, 5) if a not in exact]
                    items = [{"uri": "spotify:artist:" + fake_id(a), "name": a, "image_url": None}
                             for a in (exact + others)[:5]]
                else:
                    items = [{"uri": "spotify:playlist:" + fake_id(term + str(k)), "name": "%s %s" % (term.title(), w),
                              "description": "", "owner_username": random.choice(["spotify", "dj_kim", "me"]),
                              "image_url": None} for k, w in enumerate(["Mix", "Radio", "Essentials", "Chill"])]
                return self.send_json(200, self.page(items, q))
            if p == "/player/queue":
                cur = ST.current()
                if not cur:
                    return self.send_json(204)
                nxt = [{"uri": t["uri"], "uid": None, "provider": "queue", "track": t} for t in ST.queue]
                nxt += [{"uri": t["uri"], "uid": None, "provider": "context", "track": t}
                        for t in ST.order[ST.index + 1:ST.index + 25]]
                return self.send_json(200, {"prev_tracks": [], "track": {"uri": cur["uri"], "uid": None,
                                                                         "provider": "context", "track": cur},
                                            "next_tracks": nxt})
            if p == "/library/liked":
                uris = q.get("uris", [""])[0].split(",")
                return self.send_json(200, {"items": [{"uri": x, "liked": x in ST.liked} for x in uris]})
            if p == "/player/volume":
                return self.send_json(200, {"value": ST.volume, "max": 100})
        return self.send_json(404)

    def do_POST(self):
        p = urlparse(self.path).path
        b = self.body()
        with ST.lock:
            if p == "/library/playlists/create":
                name = (b.get("name") or "").strip()
                if not name:
                    return self.send_json(400, {"error": "empty name"})
                PLAYLISTS.insert(0, (name, "me", 0, []))
                return self.send_json(200, {"uri": "spotify:playlist:" + fake_id("p" + name)})
            if p == "/library/playlists/remove_track":
                plist = b.get("playlist_uri", "")
                songs = ST.playlist_songs.get(plist, set())
                if "position" in b:  # removing a listed song: pretend it worked
                    songs.discard(b.get("uri"))
                    return self.send_json(200, {})
                if b.get("uri") not in songs:
                    return self.send_json(404, {"error": "not in playlist"})
                songs.discard(b.get("uri"))
                return self.send_json(200, {})
            if p == "/library/playlists/add_tracks":
                plist = b.get("playlist_uri", "")
                match = [x for x in PLAYLISTS if "spotify:playlist:" + fake_id("p" + x[0]) == plist]
                if not match:
                    return self.send_json(404, {"error": "no such playlist"})
                if match[0][1] != "me":
                    return self.send_json(403, {"error": "not editable"})
                ST.playlist_songs.setdefault(plist, set()).update(b.get("uris") or [])
                return self.send_json(200, {})
            if p == "/mock/approve":
                ST.mode = "ready"
                return self.send_json(200, {})
            if p == "/mock/state":
                ST.mode = b.get("state", "ready")
                return self.send_json(200, {})
            if p == "/mock/soloist/demo":  # tests: play a playlist on the mock Soloist
                with SOLOIST.lock:
                    SOLOIST.logged_in = SOLOIST.active = True
                    uri = "spotify:playlist:" + fake_id("p" + PLAYLISTS[0][0])
                    SOLOIST.order, SOLOIST.index, SOLOIST.context_uri = context_for(uri), 0, uri
                    SOLOIST.status, SOLOIST.started, SOLOIST.position = "playing", time.time(), 0
                    SOLOIST.broadcast(SOLOIST.snapshot(), SOLOIST.queue_event())
                return self.send_json(200, {})
            if p == "/mock/soloist/end":  # tests: the song plays to its end
                with SOLOIST.lock:
                    cur = SOLOIST.cur()
                    if not SOLOIST.queue and SOLOIST.index + 1 >= len(SOLOIST.order):
                        # Nothing next: Soloist stops at the end.
                        SOLOIST.status = "paused"
                        SOLOIST.position = cur["duration"] if cur else 0
                        SOLOIST.broadcast({"type": "playback_changed", "status": "paused"},
                                          {"type": "position_sync", "position": SOLOIST.position_obj()})
                        return self.send_json(200, {"ended": True})
                    if SOLOIST.queue:
                        SOLOIST.order.insert(SOLOIST.index + 1, SOLOIST.queue.pop(0))
                    SOLOIST.index += 1
                    SOLOIST.status = "playing"
                    SOLOIST.position, SOLOIST.started = 0, time.time()
                    SOLOIST.broadcast({"type": "track_changed", "item": entity(SOLOIST.cur())},
                                      {"type": "position_sync", "position": SOLOIST.position_obj()},
                                      SOLOIST.queue_event())
                return self.send_json(200, {})
            if p == "/mock/soloist/seek_end":  # tests: jump close to the song's end
                with SOLOIST.lock:
                    cur = SOLOIST.cur()
                    if cur:
                        SOLOIST.position, SOLOIST.started = max(0, cur["duration"] - int(b.get("left_ms", 8000))), time.time()
                        SOLOIST.broadcast({"type": "position_sync", "position": SOLOIST.position_obj()})
                return self.send_json(200, {})
            if p == "/mock/soloist/pause":  # tests: you pause (the phone or the app)
                with SOLOIST.lock:
                    SOLOIST.position, SOLOIST.status = SOLOIST.pos(), "paused"
                    SOLOIST.broadcast({"type": "playback_changed", "status": "paused"},
                                      {"type": "position_sync", "position": SOLOIST.position_obj()})
                return self.send_json(200, {})
            if p == "/mock/soloist/next":  # tests: the song ends, the next one starts
                with SOLOIST.lock:
                    if SOLOIST.queue:
                        SOLOIST.order.insert(SOLOIST.index + 1, SOLOIST.queue.pop(0))
                    SOLOIST.index = min(len(SOLOIST.order) - 1, SOLOIST.index + 1)
                    SOLOIST.position, SOLOIST.started = 0, time.time()
                    SOLOIST.broadcast({"type": "track_changed", "item": entity(SOLOIST.cur())}, SOLOIST.queue_event())
                return self.send_json(200, {})
            if p == "/mock/soloist":
                with SOLOIST.lock:
                    SOLOIST.logged_in = bool(b.get("logged_in", True))
                    SOLOIST.hide_context = bool(b.get("hide_context", False))
                    SOLOIST.relink = bool(b.get("relink", False))
                    # tests: before the next play, a late "track changed"
                    # for another song (e.g. the phone's last skip).
                    SOLOIST.stale_on_play = bool(b.get("stale_on_play", False))
                    # tests: the list's songs come as Spotify's autoplay
                    # (after a playlist ends), not as the playlist itself.
                    SOLOIST.autoplay = bool(b.get("autoplay", False))
                    # tests: like Spotify's own autoplay, shuffle and repeat are
                    # ignored (no error, no options_changed) while a list
                    # started elsewhere (the phone, /mock/soloist/demo) plays.
                    SOLOIST.ignore_modes = bool(b.get("ignore_modes", False))
                    # tests: Soloist answers a seek only after this long, and
                    # sends other updates (queue) meanwhile, as in Spotify's
                    # autoplay; a held seek must not fall back to older spots.
                    SOLOIST.seek_lag_ms = int(b.get("seek_lag_ms", 0))
                    # tests: start from an empty Spotify queue (leftovers of
                    # earlier checks would change what plays next).
                    if b.get("clear_queue"):
                        SOLOIST.queue = []
                    SOLOIST.broadcast(SOLOIST.auth())
                    if SOLOIST.logged_in:
                        SOLOIST.broadcast(SOLOIST.snapshot())
                return self.send_json(200, {})
            if p == "/mock/autoplay":  # tests: what /context/autoplay answers
                ST.autoplay_status = int(b.get("status", 200))
                ST.autoplay_count = int(b.get("count", 10))
                ST.autoplay_delay = float(b.get("delay", 0))
                return self.send_json(200, {})
            if p == "/mock/search":
                ARGS.search_disabled = not b.get("enabled", True)
                return self.send_json(200, {})
            if ST.mode != "ready":
                return self.send_json(204)
            if p == "/player/play":
                uri = b.get("uri", "")
                if not uri:
                    return self.send_json(400)
                skip = b.get("skip_to_uri", "")
                if ":track:" in uri:
                    t = SEARCHED.get(uri) or next((t for ts in CONTEXTS.values() for t in ts if t["uri"] == uri), None) or make_track(7)
                    ST.load([t] + [make_track(9000 + k) for k in range(10)], 0, None, None)
                else:
                    lookup = "spotify:collection:tracks" if "collection" in uri else uri
                    tracks = context_for(lookup)
                    if ST.shuffle:
                        tracks = random.sample(tracks, len(tracks))
                    idx = next((k for k, t in enumerate(tracks) if t["uri"] == skip), 0)
                    name = next((n for n, o, l, f in PLAYLISTS if fake_id("p" + n) in uri), None)
                    if "collection" in uri:
                        name = "Liked Songs"
                    ST.load(tracks, idx, uri, name or "Album")
                return self.send_json(200)
            if p == "/player/playpause":
                if ST.current():
                    ST.set_paused(not ST.paused)
                return self.send_json(200)
            if p == "/player/pause":
                ST.set_paused(True)
                return self.send_json(200)
            if p == "/player/resume":
                ST.set_paused(False)
                return self.send_json(200)
            if p == "/player/next":
                target = b.get("uri")
                if target:
                    for k, t in enumerate(ST.order):
                        if t["uri"] == target:
                            ST.index = k
                            ST.position = 0
                            break
                else:
                    ST.advance(1)
                return self.send_json(200)
            if p == "/player/prev":
                if ST.pos() > 3000:
                    ST.position = 0
                    ST.started_at = None if ST.paused else time.time()
                else:
                    ST.advance(-1)
                return self.send_json(200)
            if p == "/player/seek":
                pos = int(b.get("position", 0))
                cur = ST.current()
                if cur:
                    new = ST.pos() + pos if b.get("relative") else pos
                    ST.position = max(0, min(cur["duration"], new))
                    ST.started_at = None if ST.paused else time.time()
                return self.send_json(200)
            if p == "/player/volume":
                v = int(b.get("volume", 0))
                ST.volume = max(0, min(100, ST.volume + v if b.get("relative") else v))
                return self.send_json(200)
            if p == "/player/shuffle_context":
                ST.shuffle = bool(b.get("shuffle_context"))
                return self.send_json(200)
            if p == "/player/repeat_context":
                ST.repeat_context = bool(b.get("repeat_context"))
                return self.send_json(200)
            if p == "/player/repeat_track":
                ST.repeat_track = bool(b.get("repeat_track"))
                return self.send_json(200)
            if p == "/player/add_to_queue":
                uri = b.get("uri", "")
                t = SEARCHED.get(uri) or next((t for ts in CONTEXTS.values() for t in ts if t["uri"] == uri), None)
                if t is None:
                    return self.send_json(400)
                ST.queue.append(t)
                return self.send_json(200)
            if p == "/library/liked":
                for x in b.get("uris", []):
                    (ST.liked.add if b.get("liked") else ST.liked.discard)(x)
                return self.send_json(200)
        return self.send_json(404)


# ---------------------------------------------------------------------------
# Mock Spotify Soloist (WebSocket API)
# ---------------------------------------------------------------------------
import base64
import hashlib
import socket
import struct


def find_track(uri):
    t = SEARCHED.get(uri)
    if t:
        return t
    for ts in CONTEXTS.values():
        for t in ts:
            if t["uri"] == uri:
                return t
    return None


def mock_cover(album):
    """ZEROSPOT_MOCK_COVERS=1: one of 8 made-up cover URLs per album (store
    screenshots seed the art cache with pictures for them)."""
    if not os.environ.get("ZEROSPOT_MOCK_COVERS"):
        return None
    return "https://i.scdn.co/image/zsmock%d" % (sum(album.encode()) % 8)


def entity(t, kind="track"):
    if not t:
        return {"uri": "", "entity_type": "unknown", "decorations": {}}
    uri = t["uri"]
    if kind == "track" and getattr(SOLOIST, "relink", False) and ":track:" in uri:
        uri = uri[:-4] + "ReLk"  # tests: Spotify plays the song under another id (relinking)
    return {"uri": uri, "entity_type": kind, "decorations": {
        "identity": {"name": t["name"]},
        # As documented: related entities wrapped in "entity". Like the real
        # Soloist, these may omit "uri" (ZeroSpot then looks the song up).
        "creators": [{"entity": {"entity_type": "artist",
                                 "decorations": {"identity": {"name": a}}}} for a in t["artist_names"]],
        "parent": {"entity": {"entity_type": "album",
                              "decorations": {"identity": {"name": t["album_name"]}}}},
        "visual_identity": {"cover": [{"url": t["album_cover_url"], "size": "default"}]
                            if t.get("album_cover_url") else []},
        "playback": {"duration_ms": t["duration"]}}}


class Soloist:
    def __init__(self):
        self.lock = threading.RLock()
        self.clients = []
        self.logged_in = False
        self.active = False
        self.status = "idle"
        self.order = []
        self.index = 0
        self.queue = []
        self.context_uri = ""
        self.context_name = ""
        self.position = 0
        self.started = None
        self.volume = 50
        self.shuffle = False
        self.repeat = "off"

    def pos(self):
        if self.status == "playing" and self.started is not None:
            return self.position + int((time.time() - self.started) * 1000)
        return self.position

    def cur(self):
        return self.order[self.index] if self.order else None

    def snapshot(self):
        return {"type": "playback_state", "status": self.status,
                "item": entity(self.cur()),
                # hide_context: like a Soloist that leaves the context out.
                "context": {"uri": "" if getattr(self, "hide_context", False) else self.context_uri,
                            "entity_type": "playlist",
                            "decorations": {"identity": {"name": self.context_name}}},
                "position": self.position_obj(), "volume": self.volume, "is_active": self.active,
                "options": {"shuffle": self.shuffle, "repeat": self.repeat, "playback_speed": 1.0, "modes": {}},
                # Like Soloist: a song started on its own (no playlist or
                # album playing) can't be shuffled.
                "available_actions": {"play": True, "shuffle": bool(self.context_uri), "set_repeat": True}}

    def position_obj(self):
        return {"position_ms": self.pos(), "timestamp_ms": int(time.time() * 1000),
                "speed": 1.0 if self.status == "playing" else 0.0}

    def queue_event(self, limit=10):
        up = [{"uid": t["uri"], "source": "queue", "item": entity(t)} for t in self.queue]
        source = "autoplay" if getattr(self, "autoplay", False) else "context"
        # Soloist's own ids (not the song's): ZeroSpot must not treat them
        # as Up Next service ids.
        up += [{"uid": "sol-" + t["uri"][-8:], "source": source, "item": entity(t)}
               for t in self.order[self.index + 1:]]
        if limit:
            up = up[:limit]
        # Most recent first, like Soloist.
        prev = [{"uid": "p" + t["uri"], "source": "context", "item": entity(t)}
                for t in reversed(self.order[max(0, self.index - 10):self.index])]
        return {"type": "queue_changed", "previous": prev, "upcoming": up}

    def auth(self):
        return {"type": "auth_state", "logged_in": self.logged_in, "is_active": self.active,
                "device_name": "Cardputer Zero"}

    def broadcast(self, *events):
        for c in list(self.clients):
            for e in events:
                try:
                    ws_send(c, e)
                except OSError:
                    self.clients.remove(c)

    def command(self, conn, msg):
        cmd = msg.get("command")
        reply = lambda e: ws_send(conn, e)
        with self.lock:
            if cmd == "get_auth_state":
                return reply(self.auth())
            if not self.logged_in:
                return reply({"type": "error", "message": "command requires authentication"})
            if cmd == "get_state":
                return reply(self.snapshot())
            if cmd == "get_queue":
                return reply(self.queue_event(msg.get("limit") or 0))
            if cmd == "activate":
                self.active = True
                reply({"type": "command_result", "command": cmd})
                return self.broadcast({"type": "device_changed", "is_active": True, "device_name": "Cardputer Zero"})
            if cmd == "play":
                uri = msg.get("uri")
                if uri:
                    if not self.active:
                        # Real Soloist: accepted, but plays on the active device.
                        return reply({"type": "command_result", "command": cmd})
                    if ":collection" in uri:
                        return reply({"type": "error", "message": "unsupported uri"})
                    if ":track:" in uri:
                        t = find_track(uri) or make_track(77)
                        self.order, self.index, self.context_uri, self.context_name = [t], 0, "", ""
                        if getattr(self, "autoplay", False):
                            # Spotify's autoplay: songs follow a single song.
                            self.order += [make_track(300 + i) for i in range(5)]
                    else:
                        tracks = context_for(uri)
                        if self.shuffle:
                            tracks = random.sample(tracks, len(tracks))
                        self.order, self.index, self.context_uri = tracks, 0, uri
                        self.context_name = next((n for n, o, l, f in PLAYLISTS if fake_id("p" + n) in uri), "Album")
                    self.position = 0
                if not self.order:
                    return reply({"type": "error", "message": "nothing to play"})
                if getattr(self, "stale_on_play", False):
                    self.stale_on_play = False
                    self.broadcast({"type": "track_changed", "item": entity(make_track(99))})
                    time.sleep(0.3)  # arrives on its own, before ours
                self.status, self.started = "playing", time.time()
                reply({"type": "command_result", "command": cmd})
                return self.broadcast(self.snapshot(), self.queue_event())
            if cmd == "pause":
                self.position, self.status = self.pos(), "paused"
                reply({"type": "command_result", "command": cmd})
                return self.broadcast({"type": "playback_changed", "status": "paused"},
                                      {"type": "position_sync", "position": self.position_obj()})
            if cmd in ("skip_next", "skip_prev"):
                if cmd == "skip_next" and self.queue:
                    self.order.insert(self.index + 1, self.queue.pop(0))
                self.index = max(0, min(len(self.order) - 1, self.index + (1 if cmd == "skip_next" else -1)))
                self.position, self.started = 0, time.time()
                reply({"type": "command_result", "command": cmd})
                return self.broadcast({"type": "track_changed", "item": entity(self.cur())},
                                      {"type": "position_sync", "position": self.position_obj()}, self.queue_event())
            if cmd == "seek":
                lag = getattr(self, "seek_lag_ms", 0)
                if lag:
                    target = int(msg.get("position_ms", 0))
                    reply({"type": "command_result", "command": cmd})
                    self.broadcast(self.queue_event())  # an update carrying no new position

                    def later():
                        time.sleep(lag / 1000.0)
                        with self.lock:
                            self.position, self.started = target, time.time()
                            self.broadcast({"type": "position_sync", "position": self.position_obj()})
                    threading.Thread(target=later, daemon=True).start()
                    return None
                self.position, self.started = int(msg.get("position_ms", 0)), time.time()
                reply({"type": "command_result", "command": cmd})
                return self.broadcast({"type": "position_sync", "position": self.position_obj()})
            if cmd == "set_volume":
                self.volume = max(0, min(100, int(msg.get("volume", 0))))
                reply({"type": "command_result", "command": cmd})
                return self.broadcast({"type": "volume_changed", "volume": self.volume})
            if cmd in ("set_shuffle", "set_repeat_context", "set_repeat_track", "set_repeat") and \
                    getattr(self, "ignore_modes", False) and self.context_uri:
                return reply({"type": "command_result", "command": cmd})  # ignored, like Spotify's autoplay
            if cmd == "set_shuffle":
                if not self.context_uri:  # ignored, like Soloist (no options_changed)
                    return reply({"type": "command_result", "command": cmd})
                self.shuffle = bool(msg.get("enabled"))
            elif cmd == "set_repeat_context":
                self.repeat = "context" if msg.get("enabled") else ("track" if self.repeat == "track" else "off")
            elif cmd == "set_repeat_track":
                self.repeat = "track" if msg.get("enabled") else ("context" if self.repeat == "context" else "off")
            elif cmd == "add_to_queue":
                t = find_track(msg.get("uri", ""))
                if not t:
                    return reply({"type": "error", "message": "unknown track"})
                self.queue.append(t)
                reply({"type": "command_result", "command": cmd})
                return self.broadcast(self.queue_event())
            elif cmd != "deactivate":
                return reply({"type": "error", "message": "unknown command " + str(cmd)})
            reply({"type": "command_result", "command": cmd})
            self.broadcast({"type": "options_changed",
                            "options": {"shuffle": self.shuffle, "repeat": self.repeat, "playback_speed": 1.0, "modes": {}}})


SOLOIST = Soloist()


def ws_send(conn, obj):
    data = json.dumps(obj).encode()
    header = bytes([0x81])
    n = len(data)
    if n < 126:
        header += bytes([n])
    elif n < 65536:
        header += bytes([126]) + struct.pack(">H", n)
    else:
        header += bytes([127]) + struct.pack(">Q", n)
    conn.sendall(header + data)


def ws_recv(conn):
    def exact(n):
        buf = b""
        while len(buf) < n:
            chunk = conn.recv(n - len(buf))
            if not chunk:
                raise ConnectionError
            buf += chunk
        return buf
    b1, b2 = exact(2)
    op, n = b1 & 0x0F, b2 & 0x7F
    if n == 126:
        n = struct.unpack(">H", exact(2))[0]
    elif n == 127:
        n = struct.unpack(">Q", exact(8))[0]
    mask = exact(4) if b2 & 0x80 else b"\0\0\0\0"
    payload = bytes(c ^ mask[i % 4] for i, c in enumerate(exact(n)))
    return op, payload


def soloist_client(conn):
    try:
        req = b""
        while b"\r\n\r\n" not in req:
            req += conn.recv(1024)
        key = [l.split(b":", 1)[1].strip() for l in req.split(b"\r\n") if l.lower().startswith(b"sec-websocket-key")][0]
        accept = base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
        conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     b"Sec-WebSocket-Accept: " + accept + b"\r\n\r\n")
        with SOLOIST.lock:
            SOLOIST.clients.append(conn)
            ws_send(conn, SOLOIST.auth())
            if SOLOIST.logged_in:
                ws_send(conn, SOLOIST.snapshot())
        while True:
            op, payload = ws_recv(conn)
            if op == 8:
                break
            if op == 9:
                continue
            try:
                msg = json.loads(payload)
            except ValueError:
                ws_send(conn, {"type": "error", "message": "malformed JSON"})
                continue
            SOLOIST.command(conn, msg)
    except (OSError, ConnectionError, IndexError):
        pass
    finally:
        with SOLOIST.lock:
            if conn in SOLOIST.clients:
                SOLOIST.clients.remove(conn)
        conn.close()


def soloist_server(port):
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(8)
    while True:
        conn, _ = srv.accept()
        threading.Thread(target=soloist_client, args=(conn,), daemon=True).start()


def main():
    global ST, ARGS
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=3678)
    ap.add_argument("--start-state", default="pairing", choices=["pairing", "logging_in", "ready"])
    ap.add_argument("--search-disabled", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--soloist-port", type=int, default=0)
    ARGS = ap.parse_args()
    ST = State(ARGS.start_state)
    if ARGS.soloist_port:
        threading.Thread(target=soloist_server, args=(ARGS.soloist_port,), daemon=True).start()
        print("mock Soloist WebSocket on 127.0.0.1:%d" % ARGS.soloist_port, flush=True)
    srv = ThreadingHTTPServer(("127.0.0.1", ARGS.port), Handler)
    print("mock go-librespot on 127.0.0.1:%d (state=%s)" % (ARGS.port, ARGS.start_state), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
