// EngineClient in Soloist mode against tools/mock_engine.py --soloist-port,
// without the queue service (tests/queue_daemon_test.py covers that).
#include "engine_client.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
using namespace spotify;
static void spin(EngineClient& c, int ms){ auto end=monotonic_ms()+ms; while(monotonic_ms()<end){ c.pump(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); } }
// Pump until the state is reached (or 5 s): sanitizer builds on CI are slow.
static bool wait_state(EngineClient& c, EngineState want){ auto end=monotonic_ms()+5000; while(monotonic_ms()<end){ c.pump(); if(c.state()==want) return true; std::this_thread::sleep_for(std::chrono::milliseconds(10)); } return false; }
static void post(int port,const char* path,const char* body){ HttpClient h("127.0.0.1",port); auto r=h.post(path,body); assert(r.status==200); }
int main(int argc,char**argv){
  const int http=argc>1?atoi(argv[1]):3997, ws=argc>2?atoi(argv[2]):3998;
  { SoloistClient dead("127.0.0.1",1); dead.start(); std::this_thread::sleep_for(std::chrono::milliseconds(300)); dead.pump(); assert(!dead.state().connected); dead.stop(); puts("offline soloist -> not connected"); }
  EngineClient c("127.0.0.1",http); SoloistClient s("127.0.0.1",ws); c.use_soloist(&s); c.set_queue_port(1); s.start(); c.start();
  post(http,"/mock/approve","{}");
  assert(wait_state(c,EngineState::PlaybackNeedsConnect)); puts("state: PlaybackNeedsConnect");
  post(http,"/mock/soloist","{\"logged_in\":true}");
  assert(wait_state(c,EngineState::Ready)); puts("state: Ready");
  Page pl; bool got=false; c.library_playlists(0,50,[&](const Page& p){pl=p;got=true;}); while(!got) spin(c,20);
  std::string uri=pl.items[2].uri; Page ct;
  for(int i=0;i<20;i++){ got=false; c.context_tracks(uri,[&](const Page& p){ct=p;got=true;}); while(!got) spin(c,20); if(ct.ready) break; spin(c,250);}
  std::vector<std::string> uris; for(auto& it:ct.items) uris.push_back(it.uri);
  bool ok=false; c.play_list(uri, "Road Trip", &ct.items[3], 3, -1, [&](const HttpResponse& r){ok=r.ok();}); spin(c,700);
  assert(ok && c.status().has_track && c.status().track.uri==uris[3] && !c.status().paused);
  printf("playing [%s] by %s, %lld ms\n", c.status().track.name.c_str(), c.status().track.artists.c_str(), (long long)c.status().track.duration_ms);
  Page q; got=false; c.queue([&](const Page& p){q=p;got=true;}); spin(c,400); got=false; c.queue([&](const Page& p){q=p;got=true;}); while(!got) spin(c,20);
  c.add_to_queue(ct.items[4]); spin(c,400);
  got=false; c.queue([&](const Page& p){q=p;got=true;}); while(!got) spin(c,20);
  assert(q.ok() && q.items.size()>=2 && q.items[1].uri==uris[4]); printf("queue: %zu entries, next=[%s] (%s)\n", q.items.size(), q.items[1].title.c_str(), q.items[1].subtitle.c_str());
  c.play_pause(); assert(c.status().paused); spin(c,500); assert(c.status().paused); puts("paused");
  auto p0=c.estimated_position_ms(); spin(c,600); assert(c.estimated_position_ms()==p0); puts("position frozen while paused");
  c.play_pause(); spin(c,1200); assert(!c.status().paused && c.estimated_position_ms()>p0); puts("resumed, position advancing");
  c.set_volume(-10,true); spin(c,400); assert(c.status().volume==40); printf("volume %d%%\n", c.status().volume_percent());
  c.seek(60000,false); spin(c,400); assert(c.estimated_position_ms()>=60000 && c.estimated_position_ms()<62000); puts("seek ok");
  c.next(); spin(c,500); assert(c.status().track.uri==uris[4]); puts("next ok");
  // A song on its own (no playlist playing): Soloist can't shuffle it.
  c.set_shuffle(true); c.set_repeat(true,false); spin(c,500);
  assert(!c.status().can_shuffle && !c.status().shuffle && c.status().repeat_context && c.status().context_uri.empty());
  puts("single song: no shuffle");
  c.play(uri,"",{}); spin(c,600); assert(c.status().context_uri==uri && c.status().context_name=="Road Trip"); printf("context play: %s\n", c.status().context_name.c_str());
  c.set_shuffle(true); spin(c,500); assert(c.status().can_shuffle && c.status().shuffle); puts("shuffle on a playlist ok");
  ok=true; c.play("spotify:user:x:collection","",[&](const HttpResponse& r){ok=r.ok();}); spin(c,400); assert(s.state().last_error=="unsupported uri"); puts("error event surfaced");
  c.stop(); s.stop(); puts("SOLOIST CLIENT OK");
}
