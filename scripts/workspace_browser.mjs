/**
 * @file workspace_browser.mjs
 * @brief Operate the dedicated NAWA Edge profile through CDP.
 */
import { readFileSync, mkdirSync, existsSync } from 'node:fs';
import { join } from 'node:path';
import { spawn } from 'node:child_process';
import { once } from 'node:events';

const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const input = JSON.parse(readFileSync(0,'utf8'));
const profile = join(input.workspace,'.nawa','edge-profile');
const activePort = join(profile,'DevToolsActivePort');
let socket;
let id = 0;

async function discovery() {
  try {
    const [port,browserEndpoint] = readFileSync(activePort,'utf8').trim().split(/\r?\n/);
    if (!/^\d{1,5}$/.test(port) || !(port > 0 && port <= 65535)) return;
    const base = 'http://127.0.0.1:' + port;
    const info = await (await fetch(base + '/json/version',optionsForRequest())).json();
    if (new URL(info.webSocketDebuggerUrl).pathname !== browserEndpoint) return;
    return {base, browserEndpoint};
  } catch { /* Profile has not started or has exited. */ }
}
function optionsForRequest() { return {signal: AbortSignal.timeout(700)}; }

async function startProfile() {
  const existing = await discovery();
  if (existing) return existing;
  const candidates = [process.env.ProgramFiles, process.env['ProgramFiles(x86)'], process.env.LOCALAPPDATA]
    .filter(Boolean).map(root => join(root,'Microsoft','Edge','Application','msedge.exe'));
  const exe = candidates.find(existsSync);
  if (!exe) throw Error('edge_not_found');
  mkdirSync(profile,{recursive:true});
  const child = spawn(exe,['--user-data-dir='+profile,'--remote-debugging-port=0',
    '--remote-debugging-address=127.0.0.1','--no-first-run','--no-default-browser-check',
    '--disable-background-mode','about:blank'],{detached:true,stdio:'ignore',windowsHide:true});
  child.on('error',()=>{});
  child.unref();
  for (let i=0;i<40;++i) {
    await delay(100);
    const result = await discovery();
    if (result) return result;
  }
  throw Error('browser_start_timeout');
}

function endpoint(base,path) {
  if (!/^\/devtools\/(page|browser)\/[-a-zA-Z0-9]+$/.test(path)) throw Error('invalid_browser_endpoint');
  return base.replace('http:','ws:') + path;
}

async function connect(url) {
  socket = new WebSocket(url);
  const abort = AbortSignal.timeout(3000);
  await once(socket,'open',{signal:abort});
}

function call(method,params={}) {
  const requestId=++id;
  return new Promise((resolve,reject) => {
    const clean=()=>{ clearTimeout(timer);socket.removeEventListener('message',onMessage); };
    const timer = setTimeout(()=>{clean();reject(Error('cdp_timeout'));},3500);
    const onMessage = event => {
      const message=JSON.parse(event.data);
      if (message.id!==requestId) return;
      clean();
      if (message.error) reject(Error('cdp_'+method+'_failed'));
      else resolve(message.result);
    };
    socket.addEventListener('message',onMessage);
    socket.send(JSON.stringify({id:requestId,method,params}));
  });
}

function selectorOf(el) {
  const path = [];
  for (let node=el;node?.nodeType===1;node=node.parentElement) {
    if (node.id) {
      const candidate='#'+CSS.escape(node.id);
      if (document.querySelectorAll(candidate).length===1) {
        path.unshift(candidate);
        break;
      }
    }
    const children=node.parentElement ? Array.from(node.parentElement.children) : [];
    const index=children.indexOf(node);
    path.unshift(node.localName+(index>=0 ? ':nth-child('+(index+1)+')' : ''));
  }
  return path.join(' > ');
}

function snapshot() {
  const controls=[];
  for (const el of document.querySelectorAll('button,a,input,textarea,select,[role=button]')) {
    if (!el.getClientRects().length || getComputedStyle(el).visibility!=='visible') continue;
    const name=el.getAttribute('aria-label') || el.labels?.[0]?.innerText || el.innerText ||
      el.getAttribute('placeholder') || el.getAttribute('name') || '';
    const field={selector:selectorOf(el),tag:el.localName,type:el.getAttribute('type'),
      name:name.trim().slice(0,100),disabled:Boolean(el.disabled)};
    if (el.matches('textarea,input[type=text],input:not([type]),input[type=search]')) {
      field.value=el.value.slice(0,100);
    }
    controls.push(field);
    if (controls.length===40) break;
  }
  return {url:location.href,title:document.title,text:(document.body?.innerText || '').slice(0,6500),controls};
}

function act(selector,value,action) {
  const matches=document.querySelectorAll(selector);
  if (matches.length!==1) return {ok:false,error:'selector_missing_or_ambiguous'};
  const el=matches[0];
  if (!el.getClientRects().length || getComputedStyle(el).visibility!=='visible' ||
      el.disabled || el.closest('[inert]')) return {ok:false,error:'element_unavailable'};
  if (action==='click') {
    if (!el.matches('button,a,input[type=button],input[type=submit],[role=button]')) {
      return {ok:false,error:'element_is_not_clickable_control'};
    }
    el.scrollIntoView({block:'center',inline:'center'});
    const rect=el.getBoundingClientRect();
    const x=rect.left+rect.width/2,y=rect.top+rect.height/2;
    if (!el.contains(document.elementFromPoint(x,y))) return {ok:false,error:'element_obscured'};
    HTMLElement.prototype.click.call(el);
    return {ok:true,status:'click_dispatched'};
  }
  if (!el.matches('textarea,input:not([type]),input[type=text],input[type=search],input[type=email],input[type=url],input[type=tel],input[type=number]') ||
      el.readOnly) return {ok:false,error:'element_is_not_editable_text'};
  const proto=el.localName==='textarea'?HTMLTextAreaElement.prototype:HTMLInputElement.prototype;
  Object.getOwnPropertyDescriptor(proto,'value').set.call(el,value);
  el.dispatchEvent(new Event('input',{bubbles:true}));
  el.dispatchEvent(new Event('change',{bubbles:true}));
  return {ok:el.value===value,status:'field_updated',value:el.value.slice(0,100)};
}

async function evaluate(expression) {
  const frame = (await call('Page.getFrameTree')).frameTree.frame.id;
  const {executionContextId} = await call('Page.createIsolatedWorld',{frameId:frame,worldName:'nawa_workspace'});
  const response=await call('Runtime.evaluate',{expression,contextId:executionContextId,returnByValue:true});
  if (response.exceptionDetails) throw Error('page_operation_failed');
  return response.result.value;
}

function validUrl(value) {
  const url=new URL(value);
  if (url.username || url.password || !(url.protocol==='https:' ||
      (url.protocol==='http:' && ['127.0.0.1','localhost','[::1]'].includes(url.hostname)))) {
    throw Error('unsupported_url');
  }
  return url.href;
}

async function main() {
  const {tool,args}=input;
  if (tool==='browser.navigate') validUrl(args.url);
  if (tool==='browser.close') {
    const running=await discovery();
    if (!running) return {ok:true,status:'already_closed'};
    await connect(endpoint(running.base,running.browserEndpoint));
    socket.send(JSON.stringify({id:++id,method:'Browser.close'}));
    return {ok:true,status:'close_requested'};
  }
  const {base}=await startProfile();
  const tabs=(await (await fetch(base+'/json/list',optionsForRequest())).json()).filter(t=>t.type==='page');
  if (tool==='browser.tabs') return {ok:true,tabs:tabs.slice(0,20).map(t=>({id:t.id,title:t.title,url:t.url}))};
  const tab=args.tab ? tabs.find(t=>t.id===args.tab) : (tabs.length===1 ? tabs[0]:null);
  if (!tab) return {ok:false,error:'choose_tab',tabs:tabs.slice(0,20).map(t=>({id:t.id,title:t.title}))};
  await connect(endpoint(base,new URL(tab.webSocketDebuggerUrl).pathname));
  if (tool==='browser.navigate') {
    const result=await call('Page.navigate',{url:validUrl(args.url)});
    if (result.errorText) return {ok:false,error:'navigation_failed'};
    return {ok:true,tab:tab.id,status:'navigation_started'};
  }
  if (tool==='browser.inspect') {
    const page=await evaluate('(()=>{'+selectorOf.toString()+';return ('+snapshot.toString()+')()})()');
    return {ok:true,tab:tab.id,...page};
  }
  if (tool==='browser.fill' || tool==='browser.click') {
    if (typeof args.selector!=='string' || !args.selector || args.selector.length>400 ||
        (tool==='browser.fill' && (typeof args.value!=='string' || args.value.length>2000))) {
      throw Error('invalid_element_arguments');
    }
    const operation=tool==='browser.fill'?'fill':'click';
    const result=await evaluate('('+act.toString()+')(...'+JSON.stringify([args.selector,args.value??'',operation])+')');
    return {tab:tab.id,...result};
  }
  return {ok:false,error:'unknown_tool'};
}

try {
  process.stdout.write(JSON.stringify(await main()));
} catch (error) {
  process.stdout.write(JSON.stringify({ok:false,error:error.message}));
} finally {
  if (socket) socket.close();
}
