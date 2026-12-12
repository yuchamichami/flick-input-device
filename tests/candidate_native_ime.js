// Offline only. This test needs a foreground input context to exercise Apple's IME.
const { app, BrowserWindow, Menu } = require('electron');
const fs = require('fs');
const path = require('path');
const [folder, kind] = process.argv.slice(-2);
const file = name => path.join(folder, name);
app.setPath('userData', file('profile'));
app.whenReady().then(async () => {
    const rich = kind.startsWith('rich');
    const win = new BrowserWindow({width: 470, height: 160, title: 'Flick 日本語入力テスト'});
    app.setAccessibilitySupportEnabled(true);
    Menu.setApplicationMenu(Menu.buildFromTemplate([{label: 'Edit', submenu: [{role:'cut'}, {role:'paste'}]}]));
    const body = rich ? '<div role="textbox" aria-multiline="true" contenteditable>前🙂後</div>' : '<textarea></textarea>';
    await win.loadURL('data:text/html;charset=utf-8,' + encodeURIComponent(body + `<script>
        const box=document.body.firstElementChild;
        if (${JSON.stringify(kind.endsWith('-blocked-paste'))}) box.addEventListener('paste',e=>e.preventDefault());
        let pending=false, starts=0, ends=0, strayReturn=0, arrowKeys=0;
        box.addEventListener('keydown', e=>{if(e.key==='ArrowLeft') arrowKeys++});
        box.addEventListener('compositionstart',()=>{pending=true;starts++});
        box.addEventListener('compositionend',()=>{pending=false;ends++});
        box.addEventListener('keydown',e=>{if(e.key==='Enter' && !e.isComposing && !pending) strayReturn++});
        box.focus();
        if(box.isContentEditable) getSelection().collapse(box.firstChild,'前🙂'.length);
    </script>`));
    app.focus({steal:true}); win.focus(); win.webContents.focus();
    fs.writeFileSync(file('ready'), '');
    const read = () => win.webContents.executeJavaScript('({text:box.isContentEditable?box.textContent:box.value, pending, starts, ends, strayReturn, arrowKeys})');
    let picked;
    const timer=setInterval(async () => {
        if (!picked && fs.existsSync(file('picked'))) {
            picked=await read();
            fs.writeFileSync(file('comma'), '');
        }
        if (fs.existsSync(file('verify'))) {
            clearInterval(timer);
            fs.writeFileSync(file('result'),JSON.stringify({picked, after:await read()}));
            app.quit();
        }
    },10);
    setTimeout(()=>app.quit(),20000).unref();
}).catch(e=>{console.error(e);app.exit(1)});
