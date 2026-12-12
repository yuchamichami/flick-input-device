// ELECTRON is a standalone test runtime. No existing browser or user profile is used.
const { app, BrowserWindow, Menu } = require('electron');
const fs = require('fs');
const path = require('path');
const [folder, kind] = process.argv.slice(-2);
const file = name => path.join(folder, name);
app.setPath('userData', file('profile'));
app.dock.hide();
app.whenReady().then(async () => {
    app.setAccessibilitySupportEnabled(true);
    const window = new BrowserWindow({show:false, opacity:0, skipTaskbar:true,
        webPreferences:{backgroundThrottling:false}});
    const content = kind.startsWith('rich')
        ? '<div role="textbox" aria-multiline="true" contenteditable="true"></div>' : '<textarea></textarea>';
    const began=kind.includes('began'), literal=kind.includes('literal');
    const prefix=kind.includes('end') ? '' : 'まえ';
    const tail=kind.includes('end') ? '' : 'うしろ';
    const first=literal ? '' : began ? 'は' : 'き';
    const seed=JSON.stringify(prefix+first+tail);
    const caret=prefix.length+first.length;
    const page = content + `<script>
        const box=document.body.firstElementChild;
        const rich=box.isContentEditable;
        const value=()=>rich ? box.textContent : box.value;
        const edits=[];
        let composing=false;
        box.addEventListener('compositionstart',()=>composing=true);
        box.addEventListener('compositionend',()=>composing=false);
        box.addEventListener('input',e=>edits.push(e.inputType));
        if (rich) box.textContent=${seed}; else box.value=${seed};
        box.focus();
        if (rich) getSelection().collapse(box.firstChild,${caret}); else box.setSelectionRange(${caret},${caret});
    </script>`;
    await window.loadURL('data:text/html;charset=utf-8,'+encodeURIComponent(page));
    Menu.setApplicationMenu(Menu.buildFromTemplate([{label:'Edit',submenu:[{
        label:'Cut', accelerator:'Command+X', click:()=>window.webContents.cut()
    },{
        label:'Paste', accelerator:'Command+V', click:async ()=>{
            if (kind.includes('collapse')) {
                // Model an IME finalizing its selection just as the edit menu runs.
                // The actual cut, paste and subsequent typing still use Blink.
                await window.webContents.executeJavaScript(`
                    if (rich) getSelection()[${JSON.stringify(kind.includes('left') ? 'collapseToStart' : 'collapseToEnd')}]();
                    else { const pos=box[${JSON.stringify(kind.includes('left') ? 'selectionStart' : 'selectionEnd')}]; box.setSelectionRange(pos,pos); }
                `);
            }
            window.webContents.paste();
        }
    }]}]));
    window.showInactive();
    window.webContents.focus();
    if (kind === 'rich-newline') {
        await window.webContents.executeJavaScript(`
            box.className='ProseMirror';
            box.innerHTML='<p>文章。</p><p><br class="ProseMirror-trailingBreak"></p>';
            getSelection().collapse(box.lastChild,0);
        `);
    }
    const client=window.webContents.debugger;
    client.attach('1.3');
    fs.writeFileSync(file('ready'),String(process.pid));
    const tick=setInterval(async () => {
        if (fs.existsSync(file('compose'))) {
            fs.unlinkSync(file('compose'));
            const text=literal ? 'こんにちわ' : began ? 'じめた' : 'ょう';
            await client.sendCommand('Input.imeSetComposition',{text,selectionStart:text.length,selectionEnd:text.length});
        }
        if (fs.existsSync(file('commit'))) {
            fs.unlinkSync(file('commit'));
            const text=literal ? 'こんにちわ' : began ? 'じめた' : 'ょう';
            await client.sendCommand('Input.insertText',{text});
            fs.writeFileSync(file('committed'),'1');
        }
        if (fs.existsSync(file('verify'))) {
            clearInterval(tick);
            const read=()=>window.webContents.executeJavaScript('({text:value(), composing, edits:[...edits]})');
            const picked=await read();
            if (literal) {
                // A still-active input method extends its existing reading on comma.
                const text=(picked.composing ? 'こんにちわ' : '')+'、';
                await client.sendCommand('Input.imeSetComposition',{text,selectionStart:text.length,selectionEnd:text.length});
                await client.sendCommand('Input.insertText',{text});
            } else await window.webContents.insertText('。');
            const next=await read();
            fs.writeFileSync(file('result'),JSON.stringify({picked,next}));
            app.quit();
        }
    },15);
    setTimeout(()=>app.quit(),20000).unref();
}).catch(error=>{console.error(error); app.exit(1);});
