#include "gba_cheats.h"
#include <cstdio>
#include <map>
using namespace gba;
struct Mem { std::map<uint32_t,uint8_t> m; uint32_t read(uint32_t a,int w){uint32_t v=0;for(int i=0;i<w;i++)v|=(uint32_t)m[a+i]<<(8*i);return v;} void write(uint32_t a,int w,uint32_t v){for(int i=0;i<w;i++)m[a+i]=v>>(8*i);} };
int fails=0;
#define CHECK(c) do{ if(!(c)){printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);fails++;} }while(0)
std::string enc(std::vector<std::pair<uint32_t,uint32_t>> v,const uint32_t*s){std::string o;char b[40];for(auto[a,c]:v){CheatCompiler::tea_encrypt(a,c,s);snprintf(b,40,"%08X %08X\n",a,c);o+=b;}return o;}
std::string raw(std::vector<std::pair<uint32_t,uint32_t>> v){std::string o;char b[40];for(auto[a,c]:v){snprintf(b,40,"%08X %08X\n",a,c);o+=b;}return o;}
void run(CheatCompiler&cc,Mem&m){run_cheat_ops(cc.ops,m);}
int main(){
  // round trip
  {uint32_t a=0x12345678,b=0x9abcdef0;CheatCompiler::tea_encrypt(a,b,CheatCompiler::kArSeeds);CheatCompiler::tea_decrypt(a,b,CheatCompiler::kArSeeds);CHECK(a==0x12345678&&b==0x9abcdef0);}
  // AR v3: master + 8-bit fill + 16 + 32 writes, encrypted, autodetected
  std::vector<std::pair<uint32_t,uint32_t>> ar={{0xC40005EC,0x00008401},{0x45455042,0x001DC0DE},{0x00224EE4,0x00000263},{0x02225BC4,0x000003E7},{0x04225BC8,0x11223344}};
  {CheatCompiler cc; CHECK(cc.compile(enc(ar,CheatCompiler::kArSeeds),0x1000000)); CHECK(cc.device==CheatCompiler::AR); Mem m; run(cc,m);
   CHECK(m.read(0x02024EE4,1)==0x63&&m.read(0x02024EE5,1)==0x63&&m.read(0x02024EE6,1)==0x63&&m.read(0x02024EE7,1)==0);
   CHECK(m.read(0x02025BC4,2)==0x3E7); CHECK(m.read(0x02025BC8,4)==0x11223344);}
  {CheatCompiler cc; CHECK(cc.compile("ARRAW:\n"+raw(ar),0x1000000)); Mem m; run(cc,m); CHECK(m.read(0x02025BC4,2)==0x3E7);}
  {CheatCompiler cc; CHECK(cc.compile(raw(ar),0x1000000)); CHECK(cc.device==CheatCompiler::AR_RAW);}
  // AR indirect (pointer + offset): 16-bit at [0x03005D8C]+0x490
  {std::vector<std::pair<uint32_t,uint32_t>> v={{0x42305D8C,(0x490/2)<<16|0x1234}};
   CheatCompiler cc; CHECK(cc.compile(enc(v,CheatCompiler::kArSeeds),0x1000000)); Mem m; m.write(0x03005D8C,4,0x02025A0C); run(cc,m); CHECK(m.read(0x02025A0C+0x490,2)==0x1234);}
  // AR condition: if [02000000]==5 then write next
  {std::vector<std::pair<uint32_t,uint32_t>> v={{0x08200000,5},{0x00200010,0x77}};
   CheatCompiler cc; CHECK(cc.compile("AR:"+enc(v,CheatCompiler::kArSeeds),0x1000000)); Mem m; run(cc,m); CHECK(m.read(0x02000010,1)==0); m.write(0x02000000,1,5); run(cc,m); CHECK(m.read(0x02000010,1)==0x77);}
  // AR block if/else/endif
  {std::vector<std::pair<uint32_t,uint32_t>> v={{0x88200000,5},{0x00200010,0x11},{0x00200011,0x22},{0,0x60000000},{0x00200012,0x33},{0,0x40000000},{0x00200013,0x44}};
   CheatCompiler cc; CHECK(cc.compile("ARRAW "+raw(v),0x1000000));
   Mem m; run(cc,m); CHECK(m.read(0x02000010,1)==0&&m.read(0x02000011,1)==0&&m.read(0x02000012,1)==0x33&&m.read(0x02000013,1)==0x44);
   Mem n; n.write(0x02000000,1,5); run(cc,n); CHECK(n.read(0x02000010,1)==0x11&&n.read(0x02000011,1)==0x22&&n.read(0x02000012,1)==0&&n.read(0x02000013,1)==0x44);}
  // AR ROM patch
  {std::vector<std::pair<uint32_t,uint32_t>> v={{0,0x18012345},{0x46C0,0}};
   CheatCompiler cc; CHECK(cc.compile("ARRAW "+raw(v),0x1000000)); CHECK(cc.patches.size()==1&&cc.patches[0].addr==0x0802468A&&cc.patches[0].value==0x46C0);}
  // AR fill special: 00000000 82xxxxxx / value, count, step
  {std::vector<std::pair<uint32_t,uint32_t>> v={{0,0x82200100},{0x10,0x01030001}};
   CheatCompiler cc; CHECK(cc.compile("ARRAW "+raw(v),0x1000000)); Mem m; run(cc,m); CHECK(m.read(0x02000100,2)==0x10&&m.read(0x02000102,2)==0x11&&m.read(0x02000104,2)==0x12&&m.read(0x02000106,2)==0);}
  // GameShark v1/v2 encrypted, autodetected
  std::vector<std::pair<uint32_t,uint32_t>> gs={{0x02025BC4,0x63},{0x12025BC6,0x3E7},{0x22025BC8,0xAABBCCDD},{0xD2000000,0x5},{0x02000020,0x9}};
  {CheatCompiler cc; CHECK(cc.compile(enc(gs,CheatCompiler::kGsSeeds),0x1000000)); CHECK(cc.device==CheatCompiler::GS); Mem m; run(cc,m);
   CHECK(m.read(0x02025BC4,1)==0x63&&m.read(0x02025BC6,2)==0x3E7&&m.read(0x02025BC8,4)==0xAABBCCDD&&m.read(0x02000020,1)==0); m.write(0x02000000,2,5); run(cc,m); CHECK(m.read(0x02000020,1)==9);}
  {CheatCompiler cc; CHECK(cc.compile("GSRAW: "+raw(gs),0x1000000)); Mem m; run(cc,m); CHECK(m.read(0x02025BC6,2)==0x3E7);}
  {CheatCompiler cc; CHECK(cc.compile(raw(gs),0x1000000)); printf("raw gs guessed %d\n",cc.device);}
  // GS ROM patch
  {CheatCompiler cc; CHECK(cc.compile("GSRAW: 60012345 000046C0",0x1000000)); CHECK(cc.patches.size()==1&&cc.patches[0].addr==0x0802468A);}
  // CodeBreaker plain
  {CheatCompiler cc; CHECK(cc.compile("82025BC4 03E7\n32025BC6 0063\n72000000 0005\n32000020 0009",0x1000000)); Mem m; run(cc,m);
   CHECK(m.read(0x02025BC4,2)==0x3E7&&m.read(0x02025BC6,1)==0x63&&m.read(0x02000020,1)==0); m.write(0x02000000,2,5); run(cc,m); CHECK(m.read(0x02000020,1)==9);}
  {CheatCompiler cc; CHECK(cc.compile("42000000 0007\n00010003 0002",0x1000000)); Mem m; run(cc,m); CHECK(m.read(0x02000000,2)==7&&m.read(0x02000002,2)==8&&m.read(0x02000004,2)==9&&m.read(0x02000006,2)==0);} // slide: 3 writes, step 2 halfword? 
  {CheatCompiler cc; CHECK(cc.compile("02025BC4:03E7",0x1000000)); Mem m; run(cc,m); CHECK(m.read(0x02025BC4,2)==0x3E7);}
  {CheatCompiler cc; CHECK(!cc.compile("hello",0x1000000)); printf("err: %s\n",cc.error.c_str());}
  printf(fails?"%d FAILED\n":"all ok\n",fails); return fails;
}
