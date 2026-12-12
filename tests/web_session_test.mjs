// Run the page controller with a deliberately stuck focus bit and HID read.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {runInNewContext} from 'node:vm';
function events() {
  const listeners = {};
  return {addEventListener(k,fn){(listeners[k]??=[]).push(fn)},emit(k,e){for(const fn of listeners[k]||[])fn(e)}};
}
const window=events(),hid=events(),elements=new Map();
const get=id=>{
  if(!elements.has(id))elements.set(id,Object.assign(events(),{id,value:'',textContent:'',selectionStart:0,selectionEnd:0,
    dataset:{},classList:{add(){},remove(){}},focus(){document.activeElement=this;this.emit('focus')}}));
  return elements.get(id);
};
const document=Object.assign(events(),{getElementById:get,body:get('body'),activeElement:get('paper'),hasFocus:()=>true});
let polls=0,releases=0,stall=false;
const device={open(){this.opened=true},close(){this.opened=false}};
hid.requestDevice=async()=>[device];
const FlickUSB={
  isEditor:()=>true,
  Editor:class{
    reset(){} snapshot(){return{value:'',start:0}} matches(){return true}
  },
  Link:class{
    async handshake(){}
    async poll(){polls++;return stall?new Promise(()=>{}):{page:0}}
    async release(){releases++} invalidate(){} async mirror(){}
  }
};
const wait=ms=>new Promise(r=>setTimeout(r,ms));
runInNewContext(readFileSync(new URL('../host/web/app.js',import.meta.url),'utf8'),
 {navigator:{hid},isSecureContext:true,document,window,FlickUSB,performance,setTimeout,clearTimeout});
await get('connect').onclick();
await wait(45);assert(polls>0);
window.emit('blur');await wait(60);
const stopped=polls;await wait(60);
assert.equal(polls,stopped);assert.equal(releases,1);
get('paper').emit('pointerdown');await wait(55);
assert(polls>stopped);
get('paper').value='入力中の文章';
stall=true;await wait(30);
hid.emit('disconnect',{device});await wait(350);
assert.equal(get('connect').disabled,false);assert.equal(get('paper').value,'入力中の文章');
assert.equal(device.opened,false);
console.log('PASS: blur with false-positive focus, explicit resume, unplug during pending read, text retained');
