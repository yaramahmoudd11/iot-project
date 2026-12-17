(() => {
  // Flask already appends its own CV panel on localhost.
  if (['localhost','127.0.0.1','[::1]'].includes(location.hostname)) return;
  const main = document.querySelector('main');
  if (!main || document.getElementById('cv-hosted')) return;
  const local = 'http://127.0.0.1:5050';
  const panel = document.createElement('section');
  panel.id = 'cv-hosted';
  panel.className = 'card';
  panel.style.cssText = 'margin:22px 0;padding:22px;min-width:0';
  panel.innerHTML = `
    <div class="eyebrow">G3 · COMPUTER VISION</div>
    <h2 style="margin:8px 0 12px">People &amp; safety analytics</h2>
    <p style="margin:0 0 14px">People count, individual dwell time, behavior flags and snapshots from the local CV service.</p>
    <div style="display:flex;gap:12px;align-items:center;flex-wrap:wrap;margin-bottom:14px">
      <button id="cv-connect" type="button" style="font:inherit;color:inherit;background:transparent;border:1px solid currentColor;border-radius:8px;padding:9px 14px;cursor:pointer">Connect live analytics</button>
      <a href="http://127.0.0.1:5050/" target="_blank" rel="noopener noreferrer">Open local dashboard</a>
      <span role="status" id="cv-connection" style="font-size:.86rem;opacity:.8">Run the Python CV service on this computer, then connect.</span>
    </div>
    <iframe title="Live Sitewatch CV analytics" id="cv-local-frame" style="width:100%;border:0;display:none;border-radius:10px" referrerpolicy="no-referrer" allow="local-network-access; local-network; loopback-network"></iframe>
    <p style="font-size:.82rem;opacity:.75;margin:12px 0 0">CV data and snapshots remain on the computer running the service. The public deployment does not store them. If the embedded view is blocked, open the local dashboard instead.</p>`;
  main.append(panel);
  const frame = panel.querySelector('#cv-local-frame');
  const status = panel.querySelector('#cv-connection');
  const button = panel.querySelector('#cv-connect');
  let connected = false, timer;
  function theme() {
    const rgb = getComputedStyle(document.body).backgroundColor.match(/\d+(?:\.\d+)?/g);
    const brightness = rgb ? 0.299*Number(rgb[0])+0.587*Number(rgb[1])+0.114*Number(rgb[2]) : 20;
    frame.contentWindow?.postMessage({type:'sitewatch-cv-theme',theme:brightness > 128 ? 'light':'dark'},local);
  }
  addEventListener('message',event => {
    if (event.origin !== local || event.source !== frame.contentWindow || event.data?.type !== 'sitewatch-cv-height') return;
    const height = Number(event.data.height);
    if (!Number.isFinite(height)) return;
    connected = true;
    clearTimeout(timer);
    frame.style.height = Math.max(400,Math.min(2400,height+4))+'px';
    status.textContent='Local CV panel connected';
    button.textContent='Reconnect';
    theme();
  });
  frame.addEventListener('load',theme);
  button.addEventListener('click',() => {
    connected=false;
    clearTimeout(timer);
    status.textContent='Connecting to local service… Allow loopback access if your browser asks.';
    frame.style.display='block'; frame.style.height='1200px';
    frame.src=local+'/cv-panel';
    timer=setTimeout(()=>{if(!connected){status.textContent='Could not verify local connection. Check Python is running or use Open local dashboard.';frame.style.display='none';}},12000);
  });
  new MutationObserver(()=>{if(connected)theme();}).observe(document.documentElement,{attributes:true,attributeFilter:['class','data-theme','style']});
})();
