# pages of programs that are started here for it: their private memory, no page twice, none of zeros
import re, subprocess, sys, time
start = {
    'python': ['python3', '-c', 'import json,re,ast,decimal,unittest,http.client,xml.dom.minidom as m,time\nd=[{"id":i,"name":"item %d"%i,"tags":[str(i*k) for k in range(5)]} for i in range(9000)]\ns=json.dumps(d);t=ast.parse(open(ast.__file__).read())\ntime.sleep(99)'],
    'node': ['node', '-e', 'const a=[];for(let i=0;i<40000;i++)a.push({id:i,name:"item "+i,f:()=>i,m:new Map([[i,"v"+i]])});const s=JSON.stringify(a);setTimeout(()=>s+a,99000)'],
    'perl': ['perl', '-e', 'use Data::Dumper;for(1..40000){$h{"key$_"}=[$_,"value $_",{a=>$_}]}$s=Dumper(\\%h);sleep 99'],
}
for name, cmd in start.items():
    try: p = subprocess.Popen(cmd)
    except FileNotFoundError: continue
    time.sleep(6)
    seen = {bytes(4096)}; out = []
    with open(f'/proc/{p.pid}/mem', 'rb', 0) as mem:
        for l in open(f'/proc/{p.pid}/maps'):
            m = re.match(r'(\w+)-(\w+) rw.p \S+ \S+ (\d+)\s*(.*)', l)
            if not m or (m[3] != '0' and m[4]): continue
            for at in range(int(m[1], 16), int(m[2], 16), 4096):
                try: mem.seek(at); b = mem.read(4096)
                except (OSError, ValueError): break
                if len(b) == 4096 and b not in seen: seen.add(b); out.append(b)
    p.kill()
    step = max(1, len(out) // 1200)
    open(sys.argv[1] + f'/{name}.pages', 'wb').write(b''.join(out[::step][:1200]))
    print(name, len(out), 'pages')
