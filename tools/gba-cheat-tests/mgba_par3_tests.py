import re
import sys
src=open(sys.argv[1]).read()
tests=re.findall(r'M_TEST_DEFINE\((\w+)\) \{(.*?)\n\}',src,re.S)
out=['#include "gba_cheats.h"','#include <cstdio>','#include <map>','using namespace gba;',
'struct Mem { std::map<uint32_t,uint8_t> m; uint32_t read(uint32_t a,int w){uint32_t v=0;for(int i=0;i<w;i++)v|=(uint32_t)m[a+i]<<(8*i);return v;} void write(uint32_t a,int w,uint32_t v){for(int i=0;i<w;i++)m[a+i]=v>>(8*i);} };',
'int fails=0,checks=0;','#define EQ(a,b,n) do{checks++; if((a)!=(b)){printf("FAIL %s: %s got %X want %X\\n",n,#a,(unsigned)(a),(unsigned)(b));fails++;}}while(0)','int main(){']
for name,body in tests:
    if 'Button' in name or name in('createSet',): continue
    lines=re.findall(r'assert_(true|false)\(set->addLine\(set, "([0-9A-F ]+)"',body)
    if not lines: continue
    out.append('{ const char* N="%s"; CheatCompiler cc; std::string t="ARRAW:";'%name)
    ok=[l for b,l in lines if b=='true']; bad=[l for b,l in lines if b=='false']
    for l in ok: out.append(' t+="%s\\n";'%l)
    out.append(' bool r=cc.compile(t,0x1000000); EQ(r,true,N); if(!r) printf("  %s\\n",cc.error.c_str());')
    for l in bad: out.append(' { CheatCompiler c2; EQ(c2.compile("ARRAW: %s",0x1000000),false,N); }'%l)
    out.append(' Mem m;')
    for st in re.split(r';\s*\n',body):
        st=st.strip()
        if st.startswith('core->reset'): out.append(' m=Mem();')
        elif st.startswith('mCheatRefresh'): out.append(' run_cheat_ops(cc.ops,m);')
        else:
            w=re.match(r'core->rawWrite(8|16|32)\(core, (0x[0-9A-Fa-f]+), -1, (0x[0-9A-Fa-f]+|\d+)\)',st)
            if w: out.append(' m.write(%s,%d,%s);'%(w.group(2),int(w.group(1))//8,w.group(3)))
            a=re.match(r'assert_int_equal\(core->rawRead(8|16|32)\(core, (0x[0-9A-Fa-f]+), -1\), (0x[0-9A-Fa-f]+|\d+)\)',st)
            if a: out.append(' EQ(m.read(%s,%d),%sU,N);'%(a.group(2),int(a.group(1))//8,a.group(3)))
    out.append('}')
out.append('printf("%d checks, %d failed\\n",checks,fails); return fails!=0; }')
open(sys.argv[2],'w').write('\n'.join(out))
