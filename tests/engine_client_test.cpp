// End-to-end test of EngineClient against tools/mock_engine.py
#include "engine_client.h"
#include <cassert>
#include <cstdio>
#include <thread>
#include <chrono>
using namespace spotify;
static void spin(EngineClient& c, int ms){ auto end=monotonic_ms()+ms; while(monotonic_ms()<end){ c.pump(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); } }
static void post(const char* path,const char* body){ HttpClient h("127.0.0.1",3999); auto r=h.post(path,body); assert(r.status==200); }
int main(){
  { HttpClient dead("127.0.0.1",1); auto r=dead.get("/status"); assert(r.transport_failed()); printf("refused: %s\n", r.error.c_str()); }
  EngineClient c("127.0.0.1",3999); c.start();
  spin(c,400); assert(c.state()==EngineState::NeedsPairing); printf("pairing code=%s url=%s\n",c.pairing().code.c_str(),c.pairing().url.c_str());
  post("/mock/approve","{}"); c.poke(); spin(c,600); assert(c.state()==EngineState::Ready); printf("ready user=%s vol=%d%%\n",c.status().username.c_str(),c.status().volume_percent());
  Page pl; bool got=false; c.library_playlists(0,50,[&](const Page& p){pl=p;got=true;}); while(!got) spin(c,20);
  assert(pl.ok() && pl.items.size()==12); printf("playlists %zu: [%s | %s]\n",pl.items.size(),pl.items[3].title.c_str(),pl.items[3].subtitle.c_str());
  std::string uri=pl.items[2].uri; Page ct; got=false;
  for(int i=0;i<20;i++){ got=false; c.context_tracks(uri,[&](const Page& p){ct=p;got=true;}); while(!got) spin(c,20); if(ct.ready) break; spin(c,250);} 
  assert(ct.ok()&&ct.ready&&ct.items.size()>10); printf("tracks %zu first=[%s / %s] %s\n",ct.items.size(),ct.items[0].title.c_str(),ct.items[0].subtitle.c_str(),format_duration(ct.items[0].duration_ms).c_str());
  c.play(uri, ct.items[3].uri); spin(c,700); assert(c.status().has_track && c.status().track.uri==ct.items[3].uri && !c.status().paused);
  printf("now playing [%s] ctx=[%s]\n",c.status().track.name.c_str(),c.status().context_name.c_str());
  c.play_pause(); assert(c.status().paused); spin(c,600); assert(c.status().paused);
  c.set_volume(5,true); spin(c,600); assert(c.status().volume==67);
  c.next(); spin(c,600); assert(c.status().track.uri==ct.items[4].uri);
  Page s; got=false; c.search(SearchType::Tracks,"blue moon & stars",0,20,[&](const Page& p){s=p;got=true;}); while(!got) spin(c,20);
  assert(s.ok()&&!s.items.empty()); printf("search[0]=%s\n",s.items[0].title.c_str());
  Page q; got=false; c.add_to_queue(s.items[0].uri); c.queue([&](const Page& p){q=p;got=true;}); while(!got) spin(c,20);
  assert(q.ok() && q.items.size()>2); printf("queue[0]=%s | queue[1]=%s\n",q.items[0].subtitle.c_str(),q.items[1].subtitle.c_str());
  { // playlists: editable flag, create, add, contains
    int editable=0; for(auto& it: pl.items) if(it.editable) ++editable;
    assert(editable>0 && editable<(int)pl.items.size()); printf("editable playlists %d of %zu\n",editable,pl.items.size());
    const std::string song=ct.items[0].uri; std::string created; got=false;
    c.create_playlist("ZeroSpot Test",[&](bool ok,const std::string& uri){assert(ok);created=uri;got=true;}); while(!got) spin(c,20);
    bool in=true; got=false; c.playlist_contains(created,song,[&](bool ok,bool v){assert(ok);in=v;got=true;}); while(!got) spin(c,20); assert(!in);
    int st=0; got=false; c.add_to_playlist(created,song,[&](const HttpResponse& r){st=r.status;got=true;}); while(!got) spin(c,20); assert(st==200);
    got=false; c.playlist_contains(created,song,[&](bool ok,bool v){assert(ok);in=v;got=true;}); while(!got) spin(c,20); assert(in);
    got=false; c.remove_from_playlist(created,song,[&](const HttpResponse& r){st=r.status;got=true;}); while(!got) spin(c,20); assert(st==200);
    got=false; c.playlist_contains(created,song,[&](bool ok,bool v){assert(ok);in=v;got=true;}); while(!got) spin(c,20); assert(!in);
    std::string not_mine; for(auto& it: pl.items) if(!it.editable){not_mine=it.uri;break;}
    got=false; c.add_to_playlist(not_mine,song,[&](const HttpResponse& r){st=r.status;got=true;}); while(!got) spin(c,20); assert(st==403);
    printf("playlist create/add/contains ok (%s)\n",created.c_str());
  }
  bool liked=false; got=false; c.set_liked(c.status().track.uri,true,[&](bool ok,bool v){assert(ok);liked=v;got=true;}); while(!got) spin(c,20);
  got=false; c.is_liked(c.status().track.uri,[&](bool ok,bool v){assert(ok);liked=v;got=true;}); while(!got) spin(c,20); assert(liked);
  c.stop(); puts("ENGINE CLIENT OK");
}
