#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroTune contributors
# SPDX-License-Identifier: MIT
"""
Mock go-librespot API server for developing ZeroTune without a Spotify
account or a Cardputer. Implements the subset of the go-librespot REST API
(api-spec.yml at the pinned commit) that ZeroTune uses, with fake data.

    python3 tools/mock_engine.py --port 3678 [--start-state pairing|ready|offline]

Extra endpoints for tests:
    POST /mock/approve       finish the device pairing flow
    POST /mock/state         {"state": "pairing"|"ready"|"logging_in"}
    POST /mock/search        {"enabled": false} to answer /search with 404
"""
import argparse
import json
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
        "artist_names": [artist] + ([random.choice(ARTISTS)] if i % 4 == 0 else []),
        "artist_uris": ["spotify:artist:" + fake_id(artist)],
        "album_name": album,
        "album_uri": album_uri or "spotify:album:" + fake_id(album),
        "album_cover_url": None,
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
    def do_GET(self):
        u = urlparse(self.path)
        q = parse_qs(u.query)
        p = u.path
        with ST.lock:
            ready = ST.mode == "ready"
            if p == "/":
                return self.send_json(200, {"playback_ready": True})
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
                    for k in range(30):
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
                    items = [{"uri": "spotify:artist:" + fake_id(term + a), "name": a, "image_url": None}
                             for a in random.sample(ARTISTS, 5)]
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
            if p == "/mock/approve":
                ST.mode = "ready"
                return self.send_json(200, {})
            if p == "/mock/state":
                ST.mode = b.get("state", "ready")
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


def main():
    global ST, ARGS
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=3678)
    ap.add_argument("--start-state", default="pairing", choices=["pairing", "logging_in", "ready"])
    ap.add_argument("--search-disabled", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    ARGS = ap.parse_args()
    ST = State(ARGS.start_state)
    srv = ThreadingHTTPServer(("127.0.0.1", ARGS.port), Handler)
    print("mock go-librespot on 127.0.0.1:%d (state=%s)" % (ARGS.port, ARGS.start_state), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
