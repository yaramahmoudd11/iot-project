(() => {
  const panel = document.createElement('section');
  panel.className = 'card cv-panel'; panel.id = 'cv-analytics';
  panel.innerHTML = `
    <div class="cv-head"><div><div class="eyebrow">G3 · COMPUTER VISION</div><h2>People &amp; safety analytics</h2></div><span id="cv-state" role="status">Starting CV service…</span></div>
    <div class="cv-kpis"><div><small>People in frame</small><strong id="cv-count">—</strong></div><div><small>Average visible dwell</small><strong id="cv-dwell">—</strong></div><div><small>Active behavior flags</small><strong id="cv-flags">—</strong></div></div>
    <div class="cv-controls"><label>Expected people (manual)<input id="cv-expected" type="number" min="0" max="1000" step="1" placeholder="Not set"></label><span id="cv-deviation" role="status">Set expected count to test deviation</span></div>
    <div class="cv-layout"><div><h3>Annotated camera</h3><div class="cv-video"><img id="cv-feed" alt="Live annotated camera feed" hidden><span id="cv-empty">Waiting for camera frames</span></div><p class="cv-note">Pose tracking · temporary IDs only · no facial recognition.</p></div><div><h3>Tracked people</h3><div id="cv-people" class="cv-people"></div></div></div>
    <h3>Recent CV activity</h3><div class="cv-table-wrap"><table class="cv-table"><thead><tr><th>Time</th><th>Person</th><th>Event</th><th>Dwell</th><th>Snapshot</th></tr></thead><tbody id="cv-events"></tbody></table></div>
    <h3>Completed tracks</h3><div class="cv-table-wrap"><table class="cv-table"><thead><tr><th>Person</th><th>Entry</th><th>Last seen</th><th>Dwell</th><th>Flags</th><th>Status</th><th>Snapshot</th></tr></thead><tbody id="cv-completed"></tbody></table></div>
    <p class="cv-note">Dwell is estimated time visible in this camera's field of view. Behavior flags are candidates for human review, not proof of danger. Photos and history are temporary and local.</p>`;
  (document.querySelector('main') || document.body).append(panel);
  const $ = id => document.getElementById(id);
  const expected = $('cv-expected');
  let initialized=false, lastFrame=null, lastDeviation=null, lastData=null;
  let deviationEvents=[];
  const duration = s => Number.isFinite(s) ? `${Math.floor(s/60)}m ${(s%60).toFixed(1)}s` : '—';
  const stamp = s => Number.isFinite(s) ? new Date(s*1000).toLocaleTimeString() : '—';
  const node=(tag,text,cls)=>{const n=document.createElement(tag); if(text!==undefined)n.textContent=text;if(cls)n.className=cls;return n;};
  const photo=(key,available)=>{if(!key||!available.has(key))return node('span','—','cv-note');const i=node('img',undefined,'cv-photo');i.src=`/api/cv/photo/${encodeURIComponent(key)}`;i.alt='Tracked person snapshot';i.loading='lazy';return i;};
  const cell=(row,value)=>{const c=node('td'); if(value instanceof Node)c.append(value);else c.textContent=value??'—'; row.append(c);};
  function table(id,rows,cols,empty){const body=$(id);body.replaceChildren();if(!rows.length){const tr=node('tr');const td=node('td',empty);td.colSpan=cols;tr.append(td);body.append(tr);return;}rows.forEach(values=>{const tr=node('tr');values.forEach(v=>cell(tr,v));body.append(tr);});}
  function render(data){
    lastData=data;
    if(!initialized){if(data.expected_count!==null&&data.expected_count!==undefined)expected.value=data.expected_count;initialized=true;}
    const people=data.people||[], visible=people.filter(p=>p.visible), available=new Set(data.available_photos||[]);
    const online=data.online===true;
    $('cv-state').textContent=online?`Live · ${data.source.toUpperCase()}`:data.error|| (data.model_ready?'Waiting for fresh camera frames':'Loading pretrained model…');
    $('cv-state').classList.toggle('cv-live',online);
    $('cv-count').textContent=online?data.count:'—';
    const avg=visible.length?visible.reduce((s,p)=>s+p.dwell,0)/visible.length:null;
    $('cv-dwell').textContent=online?duration(avg):'—';
    $('cv-flags').textContent=online?visible.reduce((s,p)=>s+p.flags.length,0):'—';
    const configured=expected.value!==''&&expected.validity.valid;
    const mismatch=online&&configured&&Number(expected.value)!==data.count;
    const deviation=$('cv-deviation');
    deviation.textContent=!online?'Count unavailable':!configured?'Set expected count to test deviation':mismatch?`COUNT DEVIATION · expected ${expected.value}, detected ${data.count}`:'Count matches expected';
    deviation.classList.toggle('cv-alert',mismatch);
    const deviationKey=mismatch?`${expected.value}/${data.count}`:null;
    if(deviationKey&&deviationKey!==lastDeviation){
      deviationEvents.unshift({type:deviation.textContent,time:data.server_time,person:'Scene',dwell:null});
      deviationEvents=deviationEvents.slice(0,20);
    }
    lastDeviation=deviationKey;
    const feed=$('cv-feed');feed.hidden=!online;$('cv-empty').hidden=online;
    if(online&&lastFrame!==data.last_frame){feed.src=`/api/cv/frame?t=${data.last_frame}`;lastFrame=data.last_frame;}
    if(!online)lastFrame=null;
    const cards=$('cv-people');cards.replaceChildren();
    if(!people.length)cards.append(node('p',online?'No active tracks':'Camera unavailable','cv-note'));
    if(data.untracked)cards.append(node('p',`${data.untracked} detection(s) awaiting tracking ID`,'cv-note'));
    for(const p of people){const card=node('article',undefined,'cv-person');card.append(photo(p.photo,available));const info=node('div');info.append(node('b',`Person ${p.id}`),node('small',`${p.status} · ${Math.round(p.confidence*100)}% detection confidence`),node('small',`Entry ${stamp(p.entry)} · Dwell ${duration(p.dwell)}`));const flag=node('span',p.flags.length?p.flags.join(' · '):'No current flag',p.flags.length?'cv-alert':'cv-note');info.append(flag);card.append(info);cards.append(card);}
    const events=[...(data.events||[]),...deviationEvents].sort((a,b)=>b.time-a.time).slice(0,80);
    table('cv-events',events.map(e=>[stamp(e.time),e.person,e.type,duration(e.dwell),photo(e.photo,available)]),5,'No CV events yet');
    table('cv-completed',(data.completed||[]).map(p=>[p.id,stamp(p.entry),stamp(p.last_seen),duration(p.dwell),p.history_flags.join(' · ')||'None',p.status,photo(p.photo,available)]),7,'No completed tracks yet');
  }
  expected.addEventListener('input',()=>{if(lastData)render(lastData);});
  async function poll(){try{const r=await fetch('/api/cv',{cache:'no-store',signal:AbortSignal.timeout(4000)});if(!r.ok)throw Error('HTTP '+r.status);render(await r.json());}catch(e){render({online:false,model_ready:true,error:'CV service disconnected',people:[],events:[],completed:[],available_photos:[],server_time:Date.now()/1000});}finally{setTimeout(poll,650);}}
  poll();
})();
