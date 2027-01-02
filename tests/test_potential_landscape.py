"""Run this standalone regression with Python 3 and local Chrome or Edge."""
from pathlib import Path
import os, re, shutil, subprocess, tempfile

test="""
<script>
try{
const $=id=>document.getElementById(id),click=id=>$(id).click(),text=id=>$(id).textContent;
function check(cond,msg){if(!cond)throw Error(msg)}
function change(id,v){$(id).value=v;$(id).dispatchEvent(new Event('change'))}
const next=()=>click('nextLesson'),choose=i=>$('experiment').querySelectorAll('button')[i].click();
const picture=()=>$('lessonMap').toDataURL();
check($('field').hidden&&text('numbers').includes('-3.0000'),'guide starts with drop');
next();click('rewindWave');
const start=picture();
$('waveTime').value=18;$('waveTime').dispatchEvent(new Event('input'));
check(text('frameLabel').includes('18 / 18')&&picture()!==start,'scrub wave');
next();
const step3=[[0,'-1.8873','19.19%','1+1'],[1,'+1.1127','1.19%','没收到外部刺激'],[2,'+0.8709','8.06%','都没收到外部刺激']];
for(const [k,x,p,lead] of step3){
  choose(k);$('numbers').querySelector('details').open=true;
  const bold=[...$('numbers').querySelectorAll('b')].map(b=>b.textContent);
  const visible=$('numbers').innerText;
  check(bold.includes(x)&&bold.includes(p),'step3 bold '+k);
  check(visible.includes(x)&&visible.includes(p)&&visible.includes(lead)&&visible.includes('由所有邻居分来的势与 B 自身的外部刺激叠加'),'step3 visible '+k);
  $('numbers').querySelector('details').open=false;
}
check(text('explain').includes('现在从空白重新开始'),'step3 explain');
next();
const pairText=()=>[...$('numbers').querySelectorAll('b')].map(x=>x.textContent);
choose(6);
check(pairText().includes('4.0000')&&pairText().includes('0.3803'),'consolidation');
const s4=[[1,'0.0000','0.0000'],[2,'1.5000','0.0000'],[3,'1.3800','0.0000'],[4,'1.2696','0.0000'],
  [5,'1.1680','0.0000'],[6,'2.9496','0.0000'],[7,'4.0000','0.3803'],[8,'3.6800','0.3803'],
  [9,'3.3856','0.3803'],[10,'4.0000','1.2450']];
for(const [win,uu,mm] of s4){
  choose(win-1);
  const b=[...$('numbers').querySelectorAll('b')].map(x=>x.textContent);
  check(b[0]===uu&&b[1]===mm,'step4 window '+win+' got '+b.join('/'));
}
choose(6);check(pairText()[0]==='4.0000'&&pairText()[1]==='0.3803','step4 default seventh');
$('numbers').querySelector('details').open=true;
check($('numbers').innerText.includes('转入')&&$('numbers').innerText.includes('定势阈值')&&$('numbers').innerText.includes('间隔保留率'),'step4 detail');
$('numbers').querySelector('details').open=false;
choose(5);check(pairText()[0]==='2.9496'&&pairText()[1]==='0.0000','before threshold');
next();check(text('numbers').includes('连不起'),'weak links');
choose(1);check(text('numbers').includes('通过'),'region test');
choose(2);const beforeRest=picture();
choose(3);check(picture()!==beforeRest&&text('numbers').includes('7 个位置'),'rest keeps region');
next();const overlay=picture();
choose(0);const single=picture();choose(1);
check(single!==picture()&&overlay!==picture()&&text('numbers').includes('两组均通过'),'probe views');
next();
check(!$('field').hidden&&text('regionCount')==='0','empty field');
click('flowFrame');
check(text('fclock').includes('扩散 0')&&text('potentialSum')==='0','pulse');
click('flowFrame');
check(text('fclock').includes('扩散 1'),'advance one frame');
click('flowOnce');
check(+text('tempCount')>0&&text('fixedCount')==='0','short trace');
click('waitFull');
check(text('tempCount')==='0','forget');
click('flowReset');click('flowEnd');
check(+text('regionCount')===3,'seed 1 candidates');
click('guideBtn');click('prevLesson');click('labBtn');
check(text('regionCount')==='3','guide isolated from free experiment');
const fixed=text('fixedCount');
click('waitFull');
check(+fixed>0&&text('fixedCount')===fixed&&text('tempCount')==='0','consolidation');
for(const selector of ['[data-group]','[data-second]']){
  document.querySelector(selector).click();
  check(!$('backField').hidden&&text('phaseTitle').includes('冻结探测'),'probe');
  click('backField');
}
click('compareField');
check(text('fixedCount')===fixed&&text('regionCount')==='3','observer read only');
const scores=[...$('compareResult').querySelectorAll('tbody tr')].map(r=>Number(r.cells[3].textContent));
check(scores[0]>scores[1]&&scores[0]>scores[2],'controls');
change('sequence','fixed');click('flowEnd');
check(text('fixedCount')==='0'&&text('tempCount')==='0','learning off');
change('sequence','shuffled');click('flowEnd');
check(text('regionCount')==='0','shuffled seed 1');
change('sequence','events');click('dropMode');
const rect=$('terrain').getBoundingClientRect();
for(const x of [4,5])$('terrain').dispatchEvent(new MouseEvent('click',{
  clientX:rect.left+rect.width*(x+.5)/13,clientY:rect.top+rect.height/2
}));
click('sendDrops');click('flowOnce');
check(text('tempCount')==='1'&&text('fclock').includes('0 / 36'),'manual input');
click('flowReset');
check(text('fixedCount')==='0'&&text('tempCount')==='0','clean reset');
document.title='PASS';
}catch(e){document.title='FAIL '+e.message}
</script>
"""


batch = """
<script>
try {
  const M=landscapeModel(),p={rho:.92,q:3,eta:1,theta:4};
  let controls=0,exact=0,runs=0;
  const totals=[0,0,0];
  for(const k of [2,3,4])for(let seed=21;seed<=40;seed++){
    const data=M.dataset(seed,k);
    runs++;
    for(const id of M.range){
      const count=rows=>rows.filter(row=>row.has(id)).length;
      if(count(data.events)!==count(data.shuffled))throw Error('frequency changed');
    }
    for(const [j,mode] of ['events','shuffled','blank'].entries()){
      const net=M.network();
      for(const row of data[mode]||[])M.learn(net,row,p);
      const before=JSON.stringify(net.edges);
      const score=M.score(net,data.patterns);
      const n=M.observe(net).filter(g=>g.pass).length;
      if(JSON.stringify(net.edges)!==before)throw Error('observer changed state');
      totals[j]+=score.gap;
      if(j===0&&n===k)exact++;
      if(j===1&&n>0)controls++;
      for(const frame of M.pulse(net,data.events[0],3).frames){
        if(!(Math.abs(frame.reduce((a,b)=>a+b,0))<1e-9))throw Error('drift');
      }
    }
  }
  if(!(totals[0]>Math.max(totals[1],totals[2])))throw Error('no separation');
  document.title='PASS runs='+runs+' means='+totals.map(v=>(v/runs).toFixed(4)).join(',')
    +' shuffled-positive='+controls+' count-matches='+exact;
}catch(e){document.title='FAIL '+e.message}
</script>
"""


def test_potential_landscape():
    run_browser(test)
    run_browser(batch)


def run_browser(script):
    chrome = next((str(c) for c in [
        os.environ.get("CHROME_BIN"), shutil.which("chromium"), shutil.which("google-chrome"),
        Path(os.getenv("ProgramFiles", "")) / "Google/Chrome/Application/chrome.exe",
        Path(os.getenv("ProgramFiles(x86)", "")) / "Microsoft/Edge/Application/msedge.exe"
    ] if c and Path(c).is_file()), None)
    if not chrome:
        raise SystemExit("Set CHROME_BIN to a Chromium browser")
    source=(Path(__file__).resolve().parents[1] / "docs/potential-landscape.html").read_text("utf8")
    with tempfile.TemporaryDirectory() as directory:
        f = Path(directory) / "index.html"
        f.write_text(source.replace("</body>", script + "</body>"), encoding="utf8")
        result = subprocess.run([
            chrome, "--headless=new", "--no-first-run", "--disable-gpu",
            "--user-data-dir=" + directory + "/profile", "--virtual-time-budget=12000",
            "--dump-dom", f.as_uri()
        ], capture_output=True, timeout=35, check=True)
        title = re.search(r"<title>(.*?)</title>", result.stdout.decode("utf8"))
        if not title or not title[1].startswith("PASS"):
            raise SystemExit(title[1] if title else "Missing browser test result")
        print(title[1])


if __name__ == "__main__":
    test_potential_landscape()
