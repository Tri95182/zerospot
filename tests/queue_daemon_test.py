#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
"""End-to-end test of the queue service against the mock engine + mock Soloist.

    python3 tests/queue_daemon_test.py ./zerospot-queue [./queue_push_test]
Starts its own mock engine (tools/mock_engine.py) and the queue service.
"""
import json
import shutil
import tempfile
import threading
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


def asked():
    return http(ENGINE, "/mock/autoplay")[1]["asked"]


def autoplay_rows():
    return [e for e in q("/state")["upcoming"] if e.get("autoplay")]


def test_autoplay(album, atracks):
    """Up Next's own autoplay (songs from the library engine)."""
    def play_album(index):
        http(ENGINE, "/mock/soloist", {"logged_in": True, "autoplay": True, "clear_queue": True})
        q("/play", {"context_uri": album, "context_name": "x",
                    "start": {"uri": atracks[index], "title": "song"}, "start_index": index % len(atracks)})
        check(wait_for(lambda: now()["uri"] == atracks[index] and not q("/state")["loading"]),
              "autoplay: album song %d plays" % index)

    check(q("/state")["autoplay"] == "spotify" and not asked(), "autoplay: Spotify's by default, the engine isn't asked")
    check(http(QUEUE, "/autoplay", {"mode": "nonsense"})[0] == 400, "autoplay: an unknown mode is refused")

    st = q("/autoplay", {"mode": "upnext"})
    check(st["autoplay"] == "upnext", "autoplay: Up Next's, chosen while running")
    play_album(-2)
    check(wait_for(lambda: len(autoplay_rows()) == 10), "autoplay: songs follow the list in Up Next")
    st = q("/state")
    check(st["upcoming"][0]["item"]["uri"] == atracks[-1] and not st["upcoming"][0].get("autoplay"),
          "autoplay: the list's last song comes first")
    check(len(asked()) == 1 and asked()[0]["context_uri"] == album and asked()[0]["recent"][-1] == atracks[-2],
          "autoplay: asked once, for the album and the songs played")
    rows = autoplay_rows()
    q("/next")
    check(wait_for(lambda: now()["uri"] == atracks[-1]), "autoplay: next -> the last list song")
    check(wait_for(lambda: now()["queue"] == [rows[0]["item"]["uri"]]), "autoplay: its first song is preloaded")
    http(ENGINE, "/mock/soloist/end", {})
    check(wait_for(lambda: now()["uri"] == rows[0]["item"]["uri"]), "autoplay: plays when the list ends")
    st = q("/state")
    check(st["mode"] == "zerospot" and st["current"].get("autoplay"), "autoplay: Up Next stays in charge")
    q("/remove", {"id": rows[1]["id"]})
    check(all(e["id"] != rows[1]["id"] for e in autoplay_rows()), "autoplay: a song can be removed")
    q("/jump", {"id": rows[-1]["id"]})
    check(wait_for(lambda: now()["uri"] == rows[-1]["item"]["uri"]), "autoplay: Enter plays its last song")
    check(wait_for(lambda: len(autoplay_rows()) == 10), "autoplay: more songs once they run out")
    check(len(asked()) == 2 and asked()[1]["context_uri"] == "" and asked()[1]["recent"][-1] == rows[-1]["item"]["uri"],
          "autoplay: ...going on from its last song")

    # Clearing Up Next: nothing after this song, so no new ones either.
    q("/clear")
    time.sleep(0.5)
    check(not autoplay_rows() and len(asked()) == 2, "autoplay: Up Next stays cleared")

    # Next while the songs are on their way: waits for them.
    http(ENGINE, "/mock/autoplay", {"delay": 1.0})
    q("/play", {"start": {"uri": atracks[0], "title": "alone"}})
    q("/next")
    check(wait_for(lambda: q("/state").get("current", {}).get("autoplay") and now()["uri"] ==
                   q("/state")["current"]["item"]["uri"]), "autoplay: next while they load -> the first one")

    # No songs: Spotify's autoplay goes on, as without this setting.
    for status, times in ((404, 1), (200, 1)):
        http(ENGINE, "/mock/autoplay", {"status": status, "count": 0})
        before = len(asked())
        play_album(-1)
        check(wait_for(lambda: len(asked()) == before + times), "autoplay: asked (HTTP %d, no songs)" % status)
        time.sleep(0.5)
        after = now()["upcoming"][0]
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: now()["uri"] == after and q("/state")["mode"] == "external"),
              "autoplay: Soloist goes on with Spotify's (%s)" % now())
        check(len(asked()) == before + times, "autoplay: not asked again and again")
    # A passing failure: asked again.
    http(ENGINE, "/mock/autoplay", {"status": 500})
    before = len(asked())
    play_album(-1)
    check(wait_for(lambda: len(asked()) == before + 1), "autoplay: asked, the engine fails")
    http(ENGINE, "/mock/autoplay", {})
    check(wait_for(lambda: len(autoplay_rows()) == 10), "autoplay: tried again")

    # Back to Spotify's: a song already in Soloist's queue still plays.
    first = autoplay_rows()[0]["item"]["uri"]
    check(wait_for(lambda: now()["queue"] == [first]), "autoplay: first song preloaded")
    q("/autoplay", {"mode": "spotify"})
    check([e["item"]["uri"] for e in autoplay_rows()] == [first], "autoplay off: only the preloaded song stays")
    http(ENGINE, "/mock/soloist/end", {})
    check(wait_for(lambda: now()["uri"] == first), "autoplay off: it plays")
    before = len(asked())
    time.sleep(0.5)
    check(len(asked()) == before, "autoplay off: the engine isn't asked any more")
    http(ENGINE, "/mock/soloist", {"logged_in": True, "clear_queue": True})


def main():
    binary = sys.argv[1]
    push_test = sys.argv[2] if len(sys.argv) > 2 else None  # tests/queue_push_test.cpp
    mock = subprocess.Popen([sys.executable, os.path.join(ROOT, "tools/mock_engine.py"), "--port", str(ENGINE),
                             "--soloist-port", str(SOLOIST)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.0)
    cache = tempfile.mkdtemp(prefix="zs-queue-test-")
    env = dict(os.environ, XDG_CACHE_HOME=cache)

    def start_daemon(*extra):
        return subprocess.Popen([binary, "--port", str(QUEUE), "--engine-port", str(ENGINE),
                                 "--soloist-port", str(SOLOIST), "--wait-ms", "2000", *extra], env=env)
    daemon = start_daemon()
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
        # (A song plays once: a queued copy of it, e.g. in the album above, goes.)
        before = [e["id"] for e in q("/state")["upcoming"] if e["item"]["uri"] != uris[10]]
        q("/queue", {"item": {"uri": uris[10], "title": tracks[10]["track"]["name"]}, "now": True})
        check(wait_for(lambda: now()["uri"] == uris[10]), "play now: the song plays")
        # (/state lists 100: a song dropped lets one more in at the end.)
        check([e["id"] for e in q("/state")["upcoming"]][:len(before)] == before, "...and Up Next stays as it was")
        q("/clear")

        # The end of the list stops, or goes on into Spotify's own autoplay
        # in Soloist, as below.

        # End of the list: stops.
        st = q("/play", {"context_uri": albums[0]["uri"], "context_name": "x",
                         "start": {"uri": atracks[-1], "title": "last"}, "start_index": len(atracks) - 1})
        check(wait_for(lambda: now()["uri"] == atracks[-1]), "last album song plays")
        time.sleep(0.4)
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: not q("/state").get("current")), "end of the list: nothing current (%s, Soloist %s)"
              % (q("/state").get("mode"), now()))

        # Pausing a second before a song's end stays paused (Soloist says
        # "paused" at the end too; that must not count as the song ending).
        q("/play", {"context_uri": albums[0]["uri"], "context_name": "x",
                    "start": {"uri": atracks[0], "title": "first"}, "start_index": 0})
        check(wait_for(lambda: now()["uri"] == atracks[0]), "pause near the end: first album song plays")
        time.sleep(0.4)
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 1200})
        check(wait_for(lambda: atracks[1] in now()["queue"], 3),
              "pause near the end: the next song is preloaded (%s)" % now()["queue"])
        http(ENGINE, "/mock/soloist/pause", {})
        time.sleep(1.5)
        check(now()["uri"] == atracks[0] and now()["status"] == "paused",
              "pause 1 s before the end: stays paused on the same song (%s)" % now())
        # ...and when it really plays to the end, Up Next goes on.
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: now()["uri"] == atracks[1], 6),
              "...played to the end: the next song (%s)" % now())
        q("/clear")

        # Sleep timer, end of this song: nothing is preloaded, and the music
        # pauses when the song ends instead of going on.
        http(ENGINE, "/mock/soloist", {"logged_in": True, "clear_queue": True})  # no songs left from before
        q("/play", {"context_uri": albums[0]["uri"], "context_name": "x",
                    "start": {"uri": atracks[0], "title": "first"}, "start_index": 0})
        check(wait_for(lambda: now()["uri"] == atracks[0] and now()["status"] == "playing"), "sleep timer: song plays")
        time.sleep(0.5)
        st = q("/sleep", {"end_of_song": True})
        check(st.get("sleep_end_of_song") is True and not st.get("sleep_at"), "sleep timer: end of song set (%s)" % st)
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 1200})
        time.sleep(1.5)
        check(atracks[1] not in now()["queue"], "sleep timer: the next song isn't preloaded (%s; next in the album %s, after %s)" % (now()["queue"], atracks[1], atracks[2]))
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: now()["status"] != "playing", 6), "sleep timer: paused at the end (%s; Up Next %s)" % (now(), {k: q("/state").get(k) for k in ("mode", "sleep_end_of_song")}))
        check(wait_for(lambda: not q("/state").get("sleep_end_of_song")), "sleep timer: off once used")
        # Minutes: a time to pause at; {} turns it off.
        before_ms = time.time() * 1000
        st = q("/sleep", {"minutes": 30})
        check(st.get("sleep_at", 0) >= before_ms + 29 * 60000 and not st.get("sleep_end_of_song"),
              "sleep timer: 30 min (%s)" % st.get("sleep_at"))
        st = q("/sleep", {})
        check(not st.get("sleep_at") and not st.get("sleep_end_of_song"), "sleep timer: off (%s)" % st)
        q("/clear")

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

        test_autoplay(albums[0]["uri"], atracks)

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

        # P / Space while the phone's music (or Spotify's autoplay) plays:
        # into Spotify's own queue, which plays it next (Up Next is idle).
        extra = uris[5]
        st = q("/queue", {"item": {"uri": extra, "title": "Extra"}, "next": True})
        check(st["mode"] == mode_before and not st["upcoming"], "queue while idle: Up Next stays idle")
        check(wait_for(lambda: extra in now()["queue"]), "queue while idle: into Spotify's queue (%s)" % now()["queue"])

        # Repeat one where Spotify ignores repeat (its autoplay): Up Next goes
        # back to the start just before the song ends; nothing is taken over.
        http(ENGINE, "/mock/soloist", {"logged_in": True, "ignore_modes": True})
        playing = now()["uri"]
        st = q("/repeat", {"mode": "track"})
        check(st["repeat"] == "track" and st["mode"] == mode_before, "repeat one while idle: Up Next keeps it")
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 1200})
        check(wait_for(lambda: now()["uri"] == playing and now()["position_ms"] < 5000, 5),
              "repeat one while idle: back to the start (%s at %d ms)" % (now()["uri"] == playing, now()["position_ms"]))
        check(q("/state")["mode"] == mode_before, "...still not taken over")
        q("/repeat", {"mode": "off"})
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 1200})
        time.sleep(1.5)
        check(now()["position_ms"] > 5000, "repeat off: no jump back")
        http(ENGINE, "/mock/soloist", {"logged_in": True})

        # Space on an album while Spotify plays its own list: the album plays
        # after the current song (its first song waits in Spotify's queue),
        # then Up Next takes over with the rest of it.
        # (Play the extra song queued above first, so Spotify's queue is empty.)
        http(ENGINE, "/mock/soloist/next", {})
        check(wait_for(lambda: not now()["queue"]), "Spotify's queue is empty again")
        spotify_song = now()["uri"]
        st = q("/queue", {"context_uri": albums[0]["uri"], "context_name": "Next album", "next": True})
        check(st["mode"] == mode_before, "list while Spotify plays: accepted, Spotify's song keeps playing (%s, %s)" % (mode_before, st["mode"]))
        check(wait_for(lambda: atracks[0] in now()["queue"], 8),
              "the album's first song waits in Spotify's queue (%s)" % now()["queue"])
        check(now()["uri"] == spotify_song, "...the current song isn't interrupted")
        http(ENGINE, "/mock/soloist/next", {})  # the song ends, Spotify plays its queue
        check(wait_for(lambda: now()["uri"] == atracks[0], 6), "the album's first song plays next")
        check(wait_for(lambda: q("/state")["mode"] == "zerospot", 6), "then Up Next takes over (%s)" % q("/state")["mode"])
        st = q("/state")
        check(st["current"]["item"]["uri"] == atracks[0] and st["upcoming_total"] == len(atracks) - 1,
              "...with the album: first song playing, the rest up next (%d)" % st["upcoming_total"])
        before_next = now()
        q("/next")
        check(wait_for(lambda: now()["uri"] == atracks[1]), "...and next plays the album's second song (before %s, now %s, state %s)" % (before_next, now(), {k: q("/state").get(k) for k in ("mode", "current")}))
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
        check(status == 200 and time.time() - started < 1.5,
              "a slow client doesn't stall Up Next (served after %.1fs)" % (time.time() - started))
        check(wait_for(lambda: "after" in cut, 10) and cut["after"] < 6,
              "the slow client is cut off (after %.1fs)" % cut.get("after", -1))
        # While a slow client is connected, the song's end still hands over
        # on time (requests are read on their own thread).
        http(ENGINE, "/mock/soloist", {"logged_in": True, "clear_queue": True})
        q("/play", {"context_uri": road["uri"], "context_name": "Road Trip", "start": start, "start_index": 30})
        wait_for(lambda: now()["uri"] == uris[30])
        slow = _socket.create_connection(("127.0.0.1", QUEUE))
        slow.send(b"GET /state HTTP/1.1\r\nX-Slow: a")
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 8000})
        check(wait_for(lambda: now()["queue"] == [uris[31]], 3),
              "preload on time with a slow client connected (%s, %s)" % (now(), q("/state")["mode"]))
        http(ENGINE, "/mock/soloist/end", {})
        check(wait_for(lambda: q("/state")["current"]["item"]["uri"] == uris[31], 2),
              "song end handled on time with a slow client connected")
        slow.close()

        # Push: GET /state?wait=<tag> answers as soon as Up Next changes,
        # with 304 when nothing changed for the wait time (2 s here).
        status, body = raw_state()
        tag = fnv_tag(body)
        started = time.time()
        status, _ = raw_state("?wait=" + tag)
        check(status == 304 and 1.5 < time.time() - started < 4,
              "wait: unchanged -> 304 after the wait (%s, %.1fs)" % (status, time.time() - started))
        got = {}

        def waiter():
            t0 = time.time()
            got["status"], got["body"] = raw_state("?wait=" + tag)
            got["after"] = time.time() - t0
        th = threading.Thread(target=waiter, daemon=True)
        th.start()
        time.sleep(0.4)
        q("/next")
        th.join(5)
        check(got.get("status") == 200 and got.get("after", 9) < 1.2,
              "wait: answered when Up Next changed (%s after %.2fs)" % (got.get("status"), got.get("after", -1)))
        check(json.loads(got.get("body") or b"{}").get("current", {}).get("item", {}).get("uri") == uris[32],
              "wait: the answer is the new Up Next")
        status, _ = raw_state("?wait=")
        check(status == 200, "wait with no tag answers at once")

        # Up Next survives a restart: saved when the service stops, restored
        # paused (nothing plays by itself), and play goes on where it was.
        q("/queue", {"item": {"uri": uris[3], "title": "Queued before restart"}})
        wait_for(lambda: now()["uri"] == uris[32])
        http(ENGINE, "/mock/soloist/seek_end", {"left_ms": 60000})
        time.sleep(0.3)
        http(ENGINE, "/mock/soloist/pause", {})
        time.sleep(0.3)
        saved_pos = now()["position_ms"]
        mode_before_stop = q("/state")["mode"]
        daemon.terminate()
        daemon.wait(5)
        check(os.path.exists(os.path.join(cache, "zerospot", "up-next.json")),
              "Up Next saved on stop (mode before: %s, files: %s)" % (mode_before_stop, os.listdir(cache)))
        daemon = start_daemon()
        time.sleep(1.0)
        st = q("/state")
        check(st.get("resume") and st["mode"] == "zerospot" and st["current"]["item"]["uri"] == uris[32],
              "restored: same song, paused (%s, %s)" % (st.get("resume"), st.get("mode")))
        check(abs(st.get("resume_position_ms", 0) - saved_pos) < 2000,
              "restored: where it was (%s vs %s)" % (st.get("resume_position_ms"), saved_pos))
        check(st["upcoming"][0]["item"]["uri"] == uris[3] and st["upcoming"][0]["queued"],
              "restored: the queued song is still next")
        check(wait_for(lambda: q("/state")["upcoming_total"] >= len(uris) - 33),
              "restored: the rest of the list loaded")
        time.sleep(0.5)
        check(now()["status"] != "playing", "restored: nothing plays by itself")
        if push_test:
            r = subprocess.run([push_test, str(ENGINE), str(SOLOIST), str(QUEUE), "resume"], timeout=30)
            check(r.returncode == 0, "the app shows the restored Up Next (queue_push_test resume)")
        q("/resume")
        check(wait_for(lambda: now()["uri"] == uris[32] and now()["status"] == "playing"), "resume: plays the song")
        check(wait_for(lambda: now()["position_ms"] >= saved_pos - 2500, 4),
              "resume: from where it was (%s, saved %s)" % (now()["position_ms"], saved_pos))
        check(not q("/state").get("resume"), "resume: no longer pending")
        if push_test:
            r = subprocess.run([push_test, str(ENGINE), str(SOLOIST), str(QUEUE)], timeout=30)
            check(r.returncode == 0, "Up Next pushes its changes to the app (queue_push_test)")
        q("/stop")
        daemon.terminate()
        daemon.wait(5)
        check(not os.path.exists(os.path.join(cache, "zerospot", "up-next.json")),
              "nothing of ours playing: nothing saved")
        daemon = start_daemon()
        time.sleep(0.8)
        check(q("/state")["mode"] == "idle", "...and the next start is empty")

        # Closed during Up Next's autoplay: it goes on from there, not from
        # the start of the finished list.
        daemon.terminate()
        daemon.wait(5)
        daemon = start_daemon("--autoplay", "upnext")
        time.sleep(0.8)
        check(q("/state")["autoplay"] == "upnext", "autoplay: set at the start (--autoplay)")
        q("/play", {"context_uri": albums[0]["uri"], "context_name": "x",
                    "start": {"uri": atracks[-1], "title": "last"}, "start_index": len(atracks) - 1})
        wait_for(lambda: len(autoplay_rows()) == 10)
        q("/next")
        wait_for(lambda: q("/state")["current"].get("autoplay"))
        song, rest = q("/state")["current"]["item"]["uri"], [e["item"]["uri"] for e in autoplay_rows()]
        check(wait_for(lambda: now()["uri"] == song), "autoplay: plays its first song")
        http(ENGINE, "/mock/soloist/pause", {})  # Soloist closes with ZeroSpot
        time.sleep(0.5)
        daemon.terminate()
        daemon.wait(5)
        daemon = start_daemon("--autoplay", "upnext")
        time.sleep(1.5)
        st = q("/state")
        check(st.get("resume") and st["current"]["item"]["uri"] == song and st["current"].get("autoplay") and
              [e["item"]["uri"] for e in st["upcoming"]] == rest and len(rest) == 9,
              "restored: the autoplay song and those after it (%d)" % len(st["upcoming"]))
    finally:
        daemon.terminate()
        mock.terminate()
        daemon.wait(5)
        mock.wait(5)
        shutil.rmtree(cache, ignore_errors=True)
    if daemon.returncode not in (0, -15):
        check(False, "queue service exited with %s" % daemon.returncode)
    print("QUEUE SERVICE OK" if not failures else "QUEUE SERVICE: %d failure(s)" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
