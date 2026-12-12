// node tests/web_test.mjs. No hardware or browser permissions used.
import assert from 'node:assert/strict';
import {readFileSync,mkdtempSync,mkdirSync,rmSync} from 'node:fs';
import {spawn,execFileSync} from 'node:child_process';
import {createInterface} from 'node:readline';
import {fileURLToPath} from 'node:url';
process.chdir(fileURLToPath(new URL('..',import.meta.url)));
const F=new Function(readFileSync('host/web/flick.js','utf8')+'\nreturn FlickUSB;')();
mkdirSync('build',{recursive:true});
const dir=mkdtempSync('build/web-test-');
try {
  execFileSync('cc',['-O2','-Wall','-Wextra','-Werror','-std=c11','-DFLICK_CANDIDATE_HOST_TEST','-Imain',
    'tests/web_firmware.c','main/candidate_strip.c','-o',dir+'/sim'],{env:{...process.env,TMPDIR:process.cwd()+'/'+dir}});
  for(const mode of ['split','fast','fallback','legacy']){
    const fast=mode!=='split';
    const child=spawn(dir+'/sim',[],{stdio:['pipe','pipe','inherit']});
    const replies=createInterface({input:child.stdout})[Symbol.asyncIterator]();
    async function cmd(id,buf=''){
      child.stdin.write(id+Buffer.from(buf).toString('hex')+'\n');
      const line=await replies.next();
      assert(!line.done);
      return Buffer.from(line.value,'hex');
    }
    const device={
      collections:fast?[{usagePage:0xff01,featureReports:[{reportId:6}]}]:[],
      sendReport(id,data){
        if(mode==='legacy'&&data[0]===0xf4){data=data.slice();data[14]=0}
        return cmd(id,data);
      },
      async receiveFeatureReport(id){
        if(mode==='fallback'&&id===6)throw Error('feature unavailable');
        const raw=await cmd(id);
        const buf=fast?Buffer.concat([Buffer.from([id]),raw],mode==='fallback'?64:undefined):raw;
        return new DataView(buf.buffer,buf.byteOffset,buf.length);
      }
    };
    try{
      const link=new F.Link(device);
      const area={value:'前🙂後',selectionStart:3,selectionEnd:3,setRangeText(w,start,end){
        this.value=this.value.slice(0,start)+w+this.value.slice(end);
        this.selectionEnd=this.selectionStart=start+w.length;
      }};
      const m=new F.Editor(area);const owner=m.owner;
      await link.handshake();await link.poll(owner,0);
      assert.equal(link.priority,mode!=='legacy');
      if(link.priority){
        const app=F.packet(0xf7,owner^8);app[7]=255;
        await cmd(3,app);
      }
      let seen=0;
      for(const word of ['が','がっこう','学校','','ん'.repeat(80),'長い文の途中で\n変換もできます。🙂','学校です']){
        await cmd('P',word);
        const x=await link.poll(owner,seen);
        assert(x.draft&&x.word===word);
        assert(m.apply(x.word,x.draft,x.seq)); seen=x.seq;
        assert.equal(area.value,'前🙂'+word+'後');
        assert(!(await link.poll(owner,seen)).seq);
      }
      await cmd('C','学校です');
      for(let i=0;i<2;i++){
        const x=await link.poll(owner,seen);
        assert(!x.draft&&x.word==='学校です');
        assert(m.apply(x.word,x.draft,x.seq));
        if(i===1)await link.reply(owner,x.seq,true);
      }
      assert.equal((await cmd('Q'))[0],0);
      assert.equal(area.value,'前🙂学校です後');
      assert(m.apply('仮',true,201));
      area.selectionEnd=area.selectionStart=0;
      assert(!m.apply('上書き',false,202));
      for(let k=0;k<2;k++){
        const bits=new Uint8Array(8112);
        for(let i=0;i<3120;i++)bits[i]=(k?i*17:i%78<8?64:0)&255;
        bits.set([70,75,76,49],8100);
        for(let i=0;i<256&&link.sent!==String(k);i++){
          await link.mirror(String(k),()=>bits,()=>true);
          await link.poll(owner,0);
        }
        assert.equal(link.sent,String(k));
      }
      await link.release();
      console.log('PASS: '+mode+', 240 UTF-8 bytes, preview, erase, lost ACK, edited caret, two verified frames');
    }finally{child.stdin.end(); child.kill()}
  }
}finally{rmSync(dir,{recursive:true,force:true})}
