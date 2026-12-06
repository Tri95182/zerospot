#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
"""End-to-end test of the queue service against the mock engine + mock Soloist.

    python3 tests/queue_daemon_test.py ./zerospot-queue
Starts its own mock engine (tools/mock_engine.py) and the queue service.
"""
import json
import os
import subprocess
import sys
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ENGINE, SOLOIST, QUEUE = 4711, 4712, 4713
failures = 0


def http(port, path, body=None, headers=None):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request("http://127.0.0.1:%d%s" % (port, path), data=data,
                                 method="GET" if body is None else "POST", headers=headers or {})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, {}


def q(path, body=None):
    if body is None and path != "/state":
        body = {}  # every command is a POST
    return http(QUEUE, path, body)[1]


def fnv_tag(body):
    h = 1469598103934665603
    for c in body:
        h = ((h ^ c) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return "%016x" % h


def raw_state(suffix=""):
    try:
        with urllib.request.urlopen("http://127.0.0.1:%d/state%s" % (QUEUE, suffix), timeout=5) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def now():
    return http(ENGINE, "/mock/soloist/now")[1]


def check(ok, what):
    global failures
    if not ok:
        failures += 1
    print(("ok   " if ok else "FAIL ") + what)


def wait_for(pred, timeout=6.0):
    end = time.time() + timeout
    while time.time() < end:
        if pred():
            return True
        time.sleep(0.1)
    return False


def list_tracks(uri):
    for _ in range(30):
        page = http(ENGINE, "/context/tracks?uri=" + uri)[1]
        if page.get("ready"):
            return page["tracks"]
        time.sleep(0.3)
    return []


def main():
    binary = sys.argv[1]
    mock = subprocess.Popen([sys.executable, os.path.join(ROOT, "tools/mock_engine.py"), "--port", str(ENGINE),
                             "--soloist-port", str(SOLOIST)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.0)
    daemon = subprocess.Popen([binary, "--port", str(QUEUE), "--engine-port", str(ENGINE),
                               "--soloist-port", str(SOLOIST)])
    try:
        time.sleep(0.8)
        http(ENGINE, "/mock/approve", {})
        http(ENGINE, "/mock/soloist", {"logged_in": True})
        time.sleep(0.5)
        playlists = http(ENGINE, "/library/playlists?offset=0&limit=50")[1]["items"]
        road = next(p for p in playlists if p["name"] == "Road Trip")
        tracks = list_tracks(road["uri"])
        uris = [t["uri"] for t in tracks]
        check(len(uris) > 40, "Road Trip has %d songs" % len(uris))

        # Start at song 30: it plays at once, then the rest of the list in order.
        start = {"uri": uris[30], "title": tracks[30]["track"]["name"]}
        st = q("/play", {"context_uri": road["uri"], "context_name": "Road Trip", "start": start, "start_index": 30})
        check(st["mode"] == "zerospot" and st["current"]["item"]["uri"] == uris[30], "plays the picked song")
        check(wait_for(lambda: now()["uri"] == uris[30]), "Soloist plays it")
        check(wait_for(lambda: q("/state")["upcoming_total"] == len(uris) - 31), "Up Next is the rest of the list")
        check(q("/state")["context_name"] == "Road Trip", "playing from Road Trip")

        # Preload: the next song waits in Soloist's queue; the end goes on to it.
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 8000})
        check(wait_for(lambda: now()["queue"] == [uris[31]]), "next song preloaded into Soloist")
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: q("/state")["current"]["item"]["uri"] == uris[31]), "song ended -> Up Next moved on")
        check(now()["uri"] == uris[31], "Soloist plays song 31")

        # Queue a song: it plays next even though song 32 was preloaded.
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 8000})
        check(wait_for(lambda: now()["queue"] == [uris[32]]), "song 32 preloaded")
        extra = {"uri": uris[5], "title": "Queued one"}
        st = q("/queue", {"item": extra})
        check(st["upcoming"][0]["item"]["uri"] == uris[5] and st["upcoming"][0]["queued"], "queued song is next")
        http(ENGINE, "/mock/soloist/end", {})  # Soloist starts the stale preload (32)...
        check(wait_for(lambda: now()["uri"] == uris[5]), "...and the service plays the queued song instead")
        check(wait_for(lambda: q("/state")["upcoming"][0]["item"]["uri"] == uris[32]), "then the list goes on at 32")

        # Next / previous from ZeroSpot.
        q("/next")
        check(wait_for(lambda: now()["uri"] == uris[32]), "next -> 32")
        q("/prev")
        check(wait_for(lambda: now()["uri"] == uris[5]), "previous -> the queued song")
        q("/next")
        check(wait_for(lambda: now()["uri"] == uris[32]), "next again -> 32")

        # The phone skips (Soloist plays its preloaded next): Up Next follows.
        time.sleep(2.3)  # the song has started: the next one gets preloaded
        check(wait_for(lambda: now()["queue"] == [uris[33]]), "33 preloaded")
        http(ENGINE, "/mock/soloist/next", {})
        check(wait_for(lambda: q("/state")["current"]["item"]["uri"] == uris[33]), "phone skip followed")

        # Remove, jump, shuffle, repeat.
        st = q("/state")
        nxt = st["upcoming"][0]
        st = q("/remove", {"id": nxt["id"]})
        check(st["upcoming"][0]["item"]["uri"] == uris[35], "removed song 34 from Up Next")
        st = q("/jump", {"id": "c40"})
        check(st["current"]["item"]["uri"] == uris[40] and wait_for(lambda: now()["uri"] == uris[40]), "jump to 40")
        st = q("/shuffle", {"enabled": True})
        check(st["shuffle"] and st["upcoming_total"] > 30, "shuffle keeps every song")
        st = q("/shuffle", {"enabled": False})
        check(st["upcoming"][0]["item"]["uri"] == uris[41], "shuffle off -> back in list order")
        # (the next round: every song but the removed one, this one again last)
        st = q("/repeat", {"mode": "context"})
        check(st["repeat"] == "context" and st["upcoming_total"] == len(uris) - 1,
              "repeat: the list wraps (%d up next)" % st["upcoming_total"])
        q("/repeat", {"mode": "off"})

        # The app polls /state?if=<fingerprint>: 304 and no body while Up Next
        # is unchanged, the full list as soon as anything changes.
        status, body = raw_state()
        tag = fnv_tag(body)
        status2, body2 = raw_state("?if=" + tag)
        check(status2 == 304 and body2 == b"", "unchanged Up Next -> 304, no body (%d, %d bytes)" % (status2, len(body2)))
        status3, body3 = raw_state("?if=0000000000000000")
        check(status3 == 200 and fnv_tag(body3) == tag, "other fingerprint -> the full list")
        q("/shuffle", {"enabled": True})
        status4, body4 = raw_state("?if=" + tag)
        check(status4 == 200 and json.loads(body4)["shuffle"], "changed Up Next -> the full list again")
        q("/shuffle", {"enabled": False})

        # Play a whole list (no start song): starts once the list is loaded.
        albums = http(ENGINE, "/library/albums?offset=0&limit=5")[1]["items"]
        st = q("/play", {"context_uri": albums[0]["uri"], "context_name": albums[0]["name"]})
        check(st["loading"], "album loading")
        atracks = [t["uri"] for t in list_tracks(albums[0]["uri"])]
        check(wait_for(lambda: now()["uri"] == atracks[0]), "album plays from its first song")

        # Liked Songs plays all the way, not just 16 songs.
        st = q("/play", {"context_uri": "spotify:collection:tracks", "context_name": "Liked Songs"})
        check(wait_for(lambda: q("/state")["upcoming_total"] > 20), "Liked Songs: %d songs up next" % q("/state")["upcoming_total"])

        # Space on a whole album: its songs play next, in album order, before
        # songs queued earlier with P.
        q("/play", {"context_uri": road["uri"], "context_name": "Road Trip", "start": start, "start_index": 30})
        wait_for(lambda: q("/state")["mode"] == "zerospot" and not q("/state").get("loading"))
        queued_first = {"uri": uris[60], "title": tracks[60]["track"]["name"]}
        q("/queue", {"item": queued_first})
        q("/queue", {"context_uri": albums[0]["uri"], "context_name": "Album", "next": True})
        check(wait_for(lambda: [e["item"]["uri"] for e in q("/state")["upcoming"][:len(atracks)]] == atracks),
              "Space on an album: all its songs next, in album order")
        check(q("/state")["upcoming"][len(atracks)]["item"]["uri"] == uris[60], "...before the song queued earlier")
        # Enter on a played song in Up Next: plays again now, Up Next goes on.
        before = [e["id"] for e in q("/state")["upcoming"]]
        q("/queue", {"item": {"uri": uris[10], "title": tracks[10]["track"]["name"]}, "now": True})
        check(wait_for(lambda: now()["uri"] == uris[10]), "play now: the song plays")
        check([e["id"] for e in q("/state")["upcoming"]] == before, "...and Up Next stays as it was")
        q("/clear")

        # Without ZeroSpot's autoplay (the library engine gives no station):
        # the end of the list stops / goes on in Soloist, as below.
        http(ENGINE, "/mock/autoplay", {"enabled": False})

        # End of the list: stops.
        st = q("/play", {"context_uri": albums[0]["uri"], "context_name": "x",
                         "start": {"uri": atracks[-1], "title": "last"}, "start_index": len(atracks) - 1})
        check(wait_for(lambda: now()["uri"] == atracks[-1]), "last album song plays")
        time.sleep(0.4)
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: not q("/state").get("current")), "end of the list: nothing current (%s, Soloist %s)"
              % (q("/state").get("mode"), now()))

        # Next right after starting an album, while its list still loads:
        # the next song once the list is there (not the album's first song).
        q("/play", {"context_uri": albums[0]["uri"], "context_name": "x",
                    "start": {"uri": atracks[-2], "title": "second to last"}, "start_index": len(atracks) - 2})
        loading_then = q("/state").get("loading")
        q("/next")
        check(wait_for(lambda: now()["uri"] == atracks[-1]),
              "next while the list loads (loading=%s): the next song (%s)" % (loading_then, now()["uri"]))
        time.sleep(1.5)
        check(now()["uri"] == atracks[-1], "...and it stays there")

        # Skip forward on the last song: on into Spotify's autoplay (Soloist's
        # own list), as when the song ends by itself; Up Next hands over.
        http(ENGINE, "/mock/soloist", {"logged_in": True, "autoplay": True})
        st = q("/play", {"context_uri": albums[0]["uri"], "context_name": "x",
                         "start": {"uri": atracks[-1], "title": "last"}, "start_index": len(atracks) - 1})
        check(wait_for(lambda: now()["uri"] == atracks[-1]), "last album song plays (autoplay on)")
        check(wait_for(lambda: len(now()["upcoming"]) > 0), "Soloist lists autoplay songs after it")
        autoplay_first = now()["upcoming"][0]
        q("/next")
        check(wait_for(lambda: now()["uri"] == autoplay_first and now()["status"] == "playing"),
              "next on the last song: autoplay plays (%s)" % now())
        check(wait_for(lambda: q("/state")["mode"] == "external"), "...and Up Next hands over to Spotify")
        http(ENGINE, "/mock/soloist", {"logged_in": True})

        # ZeroSpot's autoplay (engine patch 0002): near the end of the list Up
        # Next asks the library engine for Spotify's station and plays its
        # songs after the list, still as Up Next's own songs.
        http(ENGINE, "/mock/autoplay", {"enabled": True})
        asked_before = http(ENGINE, "/mock/autoplay")[1]["requests"]
        q("/play", {"context_uri": albums[0]["uri"], "context_name": "x",
                    "start": {"uri": atracks[-2], "title": "second to last"}, "start_index": len(atracks) - 2})
        check(wait_for(lambda: any(e.get("autoplay") for e in q("/state")["upcoming"]), 10),
              "autoplay songs follow the list in Up Next")
        info = http(ENGINE, "/mock/autoplay")[1]
        check(info["requests"] == asked_before + 1, "asked the engine once (%d)" % (info["requests"] - asked_before))
        check(info["last"]["context_uri"] == albums[0]["uri"] and atracks[-2] in info["last"]["recent"],
              "seeded with the album and the songs played")
        st = q("/state")
        check(st["upcoming"][0]["item"]["uri"] == atracks[-1] and not st["upcoming"][0].get("autoplay"),
              "the list's last song comes first")
        autoplay_songs = [e for e in st["upcoming"] if e.get("autoplay")]
        q("/next")
        check(wait_for(lambda: now()["uri"] == atracks[-1]), "next: the last list song")
        check(wait_for(lambda: now()["queue"] == [autoplay_songs[0]["item"]["uri"]]),
              "the first autoplay song preloaded into Soloist (%s)" % now()["queue"])
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: now()["uri"] == autoplay_songs[0]["item"]["uri"]), "after the list: autoplay plays")
        st = q("/state")
        check(st["mode"] == "zerospot" and st["current"].get("autoplay"), "...as Up Next's own (no hand-over)")
        target = [e for e in st["upcoming"] if e.get("autoplay")][3]
        q("/jump", {"id": target["id"]})
        check(wait_for(lambda: now()["uri"] == target["item"]["uri"]), "Enter on an autoplay song plays it")
        gone = [e for e in q("/state")["upcoming"] if e.get("autoplay")][0]
        q("/remove", {"id": gone["id"]})
        check(all(e["id"] != gone["id"] for e in q("/state")["upcoming"]), "Del takes an autoplay song out")
        # Repeat on: no autoplay.
        q("/repeat", {"mode": "context"})
        check(not any(e.get("autoplay") for e in q("/state")["upcoming"]), "repeat on: no autoplay songs listed")
        q("/repeat", {"mode": "off"})

        # The phone plays something else: the service hands over.
        q("/play", {"context_uri": road["uri"], "context_name": "Road Trip", "start": start, "start_index": 30})
        wait_for(lambda: now()["uri"] == uris[30])
        http(ENGINE, "/mock/soloist/demo", {})  # a different playlist starts on the "phone"
        check(wait_for(lambda: q("/state")["mode"] == "external"), "phone took over -> external")
        q("/next")
        check(wait_for(lambda: now()["uri"] != uris[30]), "next still works (forwarded to Soloist)")

        # Relinked songs (Spotify plays them under another id): still ours,
        # also when a late event for another song (e.g. the phone's last
        # skip) arrives just before ours (seen in CI: Up Next let go).
        http(ENGINE, "/mock/soloist", {"logged_in": True, "relink": True, "stale_on_play": True})
        st = q("/play", {"context_uri": road["uri"], "context_name": "Road Trip", "start": start, "start_index": 30})
        check(wait_for(lambda: now()["uri"] == uris[30]), "relinked: plays song 30")
        time.sleep(1.0)
        check(q("/state")["mode"] == "zerospot", "relinked: still Up Next's (not handed over)")
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 8000})
        check(wait_for(lambda: now()["queue"] == [uris[31]]), "relinked: next song preloaded")
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: q("/state")["current"]["item"]["uri"] == uris[31]), "relinked: moved on to 31")
        check(q("/state")["mode"] == "zerospot", "relinked: still Up Next's after the song change")
        http(ENGINE, "/mock/soloist", {"logged_in": True, "relink": False})

        # P on a whole album: its songs go to the end of Up Next.
        q("/play", {"context_uri": road["uri"], "context_name": "Road Trip", "start": start, "start_index": 30})
        wait_for(lambda: now()["uri"] == uris[30])
        wait_for(lambda: q("/state")["upcoming_total"] == len(uris) - 31)
        n0 = q("/state")["upcoming_total"]
        st = q("/queue", {"context_uri": albums[0]["uri"], "context_name": albums[0]["name"]})
        check(wait_for(lambda: q("/state")["upcoming_total"] == n0 + len(atracks), 20),
              "P on an album queues its %d songs (%d -> %d)" % (len(atracks), n0, q("/state")["upcoming_total"]))
        first_queued = q("/state")["upcoming"][0]
        check(first_queued["queued"] and first_queued["item"]["uri"] == atracks[0], "queued album comes first")

        # Del x5: Up Next is cleared, the current song keeps playing.
        st = q("/clear")
        check(st["upcoming_total"] == 0 and st["current"]["item"]["uri"] == uris[30], "clear empties Up Next")
        check(now()["uri"] == uris[30] and now()["status"] == "playing", "clear keeps the song playing")

        # Stop (hold Esc).
        st = q("/stop")
        check(st["mode"] == "idle" and not st.get("current"), "stop clears Up Next")
        check(wait_for(lambda: now()["status"] == "paused"), "stop pauses Soloist")

        # Music started elsewhere (the phone) while Up Next is idle: Next and
        # Previous skip in Soloist's own list and leave Up Next as it was.
        http(ENGINE, "/mock/soloist/demo", {})
        check(wait_for(lambda: now()["status"] == "playing"), "the phone plays a playlist")
        time.sleep(0.5)
        mode_before = q("/state")["mode"]
        first = now()["uri"]
        st = q("/next")
        check(st["mode"] == mode_before, "next while idle leaves Up Next's mode (%s -> %s)" % (mode_before, st["mode"]))
        check(wait_for(lambda: now()["uri"] != first), "next while idle skips in Soloist")
        st = q("/prev")
        check(st["mode"] == mode_before, "previous while idle leaves Up Next's mode")
        check(wait_for(lambda: now()["uri"] == first), "previous while idle goes back in Soloist")

        # Spotify ignores shuffle and repeat in its own autoplay: the app asks
        # Up Next to take the playing song over, from where it is.
        playing = now()["uri"]
        st = q("/adopt", {"item": {"uri": playing, "title": "Taken over"}, "position_ms": 60000})
        check(st["mode"] == "zerospot" and st["current"]["item"]["uri"] == playing,
              "adopt: Up Next drives the playing song")
        check(wait_for(lambda: now()["uri"] == playing and now()["position_ms"] >= 59000, 8),
              "adopt: it carries on from where it was (%d ms)" % now()["position_ms"])
        st = q("/repeat", {"mode": "track"})
        check(st["repeat"] == "track", "adopt: repeat one is Up Next's now")
        q("/repeat", {"mode": "off"})
        q("/stop")

        # Browsers can't drive it.
        code, _ = http(QUEUE, "/next", {}, {"Origin": "http://evil.example"})
        check(code == 403, "a request with Origin is refused")

        # A local client trickling one byte every 0.5 s is cut off by the
        # overall deadline; others are served again within a few seconds.
        import socket as _socket
        import threading as _threading
        cut = {}

        def trickle():
            s = _socket.create_connection(("127.0.0.1", QUEUE))
            started = time.time()
            try:
                for ch in b"GET /state HTTP/1.1\r\nX-Slow: " + b"a" * 60:
                    s.send(bytes([ch]))
                    time.sleep(0.5)
            except OSError:
                pass
            cut["after"] = time.time() - started
            s.close()
        _threading.Thread(target=trickle, daemon=True).start()
        time.sleep(0.3)
        started = time.time()
        status, _ = http(QUEUE, "/state")
        check(status == 200 and time.time() - started < 5,
              "a slow client doesn't stall Up Next (served after %.1fs)" % (time.time() - started))
        check(wait_for(lambda: "after" in cut, 10) and cut["after"] < 6,
              "the slow client is cut off (after %.1fs)" % cut.get("after", -1))
    finally:
        daemon.terminate()
        mock.terminate()
        daemon.wait(5)
        mock.wait(5)
    if daemon.returncode not in (0, -15):
        check(False, "queue service exited with %s" % daemon.returncode)
    print("QUEUE SERVICE OK" if not failures else "QUEUE SERVICE: %d failure(s)" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
