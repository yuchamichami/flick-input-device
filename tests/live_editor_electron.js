// Local Electron test document. No profile, extensions or external sites.
const {app,BrowserWindow}=require('electron');
const path=require('node:path');
app.setPath('userData',process.argv.at(-1));
app.dock.hide();
app.whenReady().then(async()=>{
  app.setAccessibilitySupportEnabled(true);
  const win=global.win=new BrowserWindow({width:440,height:130,show:false,skipTaskbar:true});
  const doc='<html><meta charset="utf-8"><title>Flick 入力テスト</title><body>'+
    '<div role="textbox" class="ProseMirror" contenteditable="true" aria-multiline="true"><p>F0</p></div>'+
    '<script>const t=document.querySelector("div");t.focus();window.getSelection().collapse(t.firstChild.firstChild,2)</script></body></html>';
  await win.loadURL('data:text/html;charset=utf-8,'+encodeURIComponent(doc));
  win.showInactive();
  win.webContents.focus();
  process.stdout.write('ready\n');
  setTimeout(()=>app.quit(),10000);
});
