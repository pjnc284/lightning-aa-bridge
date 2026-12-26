#!/usr/bin/env python3
"""Local dashboard for the trips and charges the receiver stored. Standard library only.

  python dashboard.py --data C:\\AA-Bridge\\data          then open http://127.0.0.1:8098/
  python dashboard.py --data ... --places cities15000.txt   names the long trips' towns (a GeoNames city list, looked up locally)
  python dashboard.py --data ... --map osm                  draws the long trips' routes over OpenStreetMap (the browser downloads the map pictures)

It only reads <data>/trip/*.json and <data>/charge/*.json (what receiver.py writes) and listens on 127.0.0.1 by default:
the documents are your driving history, so do not put this behind the public proxy. The page reloads the data every minute.
"""
import argparse, glob, json, os, sys, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # journeys.py sits beside this file (also when run with python -I)
import journeys


def load(data_dir):
    out = []
    files = [(f, False) for kind in ("trip", "charge") for f in glob.glob(os.path.join(data_dir, kind, "*.json"))]
    files += [(f, True) for f in glob.glob(os.path.join(journeys.sample_path(data_dir), "sample-*.json"))]   # the sample long trip, when added
    for f, sample in files:
            try:
                with open(f, "rb") as fh:
                    d = json.load(fh)
                if isinstance(d, dict) and d.get("kind") in ("trip", "charge") and bool(d.get("sample")) == sample:
                    out.append(d)
            except (OSError, ValueError) as e:
                sys.stderr.write("skipping %s: %s\n" % (f, e))
    out.sort(key=lambda d: (d.get("wall_start") or 0, d.get("seq") or 0))
    return out


PAGE = r"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>F-150 Lightning: trips and charges</title>
<style>
.viz-root{color-scheme:light;--surface-0:#f6f6f4;--surface-1:#fff;--border:#e3e3e0;--grid:#ececea;--text-primary:#191919;--text-secondary:#666;
  --series-1:#257de0;--series-2:#f47230;--regen:#1a9a3c;--heater:#d63c3c;--cool:#0e93ad;--good:#0aac23;--warning:#b77d00;--critical:#dc3c3d}
@media (prefers-color-scheme:dark){:root:where(:not([data-theme="light"])) .viz-root{color-scheme:dark;--surface-0:#111;--surface-1:#191919;--border:#2c2c2c;
  --grid:#262626;--text-primary:#efefef;--text-secondary:#9c9c9c;--series-1:#338ced;--series-2:#e76624;--regen:#3cbf5e;--heater:#f0605e;--cool:#3cc3dc;--warning:#fbb315;--critical:#eb6263}}
:root[data-theme="dark"] .viz-root{color-scheme:dark;--surface-0:#111;--surface-1:#191919;--border:#2c2c2c;--grid:#262626;--text-primary:#efefef;
  --text-secondary:#9c9c9c;--series-1:#338ced;--series-2:#e76624;--regen:#3cbf5e;--heater:#f0605e;--cool:#3cc3dc;--warning:#fbb315;--critical:#eb6263}
*{box-sizing:border-box}
body{margin:0;font:14px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif}
.viz-root{background:var(--surface-0);color:var(--text-primary);min-height:100vh;padding:24px 28px 40px}
header{display:flex;align-items:baseline;gap:16px;flex-wrap:wrap;margin-bottom:18px}
h1{font-size:20px;margin:0;font-weight:650}
h2{font-size:15px;margin:0 0 2px;font-weight:620}
.sub{color:var(--text-secondary);font-size:13px}
.controls{margin-left:auto;display:flex;gap:8px;align-items:center}
button,select{font:inherit;color:var(--text-primary);background:var(--surface-1);border:1px solid var(--border);border-radius:8px;padding:5px 10px;cursor:pointer}
.tiles{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:12px;margin-bottom:16px}
.tile,.card{background:var(--surface-1);border:1px solid var(--border);border-radius:12px}
.tile{padding:12px 14px}
.tile .k{color:var(--text-secondary);font-size:12.5px}
.tile .v{font-size:24px;font-weight:650;margin-top:2px;font-variant-numeric:tabular-nums}
.tile .u{font-size:13px;color:var(--text-secondary);font-weight:400;margin-left:3px}
.tile .n{font-size:12px;color:var(--text-secondary)}
.grid2{display:grid;grid-template-columns:repeat(auto-fit,minmax(420px,1fr));gap:12px;margin-bottom:16px}
.card{padding:14px 16px;position:relative}
.card .sub{margin-bottom:8px}
svg{display:block;width:100%;overflow:visible}
svg text{fill:var(--text-secondary);font-size:11.5px}
.tip{position:fixed;pointer-events:none;background:var(--surface-1);border:1px solid var(--border);border-radius:8px;padding:7px 10px;font-size:12.5px;
  box-shadow:0 4px 14px rgba(0,0,0,.18);display:none;z-index:9;white-space:nowrap;color:var(--text-primary)}
.tip b{font-weight:620}
table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums;font-size:13px}
th,td{padding:6px 8px;border-bottom:1px solid var(--border);text-align:right;white-space:nowrap}
th{color:var(--text-secondary);font-weight:500;font-size:12px;position:sticky;top:0;background:var(--surface-1)}
th:first-child,td:first-child{text-align:left}
.scroll{overflow-x:auto}
.flag{display:inline-flex;align-items:center;gap:4px;font-size:12px;color:var(--text-primary)}
.flag i{font-style:normal;font-weight:700}
.flag.sample{border:1px dashed var(--text-secondary);border-radius:6px;padding:0 6px;color:var(--text-secondary)} .flag.warn i{color:var(--warning)} .flag.bad i{color:var(--critical)} .flag.ok i{color:var(--good)}
.muted{color:var(--text-secondary)}
.empty{padding:40px;text-align:center;color:var(--text-secondary)}
tr.row{cursor:pointer} tr.row:hover td{background:var(--grid)} tr.row td:first-child::before{content:"\25b8";display:inline-block;width:14px;color:var(--text-secondary)}
tr.row.open td:first-child::before{content:"\25be"}
tr.mrow td{text-align:left;cursor:pointer;background:var(--surface-0);font-weight:620;padding:8px 10px;border-bottom:1px solid var(--border)}
tr.mrow:hover td{background:var(--grid)} tr.mrow .caret::before{content:"\25b8";display:inline-block;width:16px;color:var(--text-secondary)} tr.mrow.open .caret::before{content:"\25be"}
tr.mrow.inyear td{padding-left:26px;font-weight:560} tr.mrow.yrow td{font-weight:680}
tr.mrow .msum{font-weight:400;color:var(--text-secondary);margin-left:14px}
tr.detail td{background:var(--surface-0);text-align:left;white-space:normal;padding:10px 14px 14px}
.dgrid{display:grid;grid-template-columns:repeat(auto-fill,minmax(210px,1fr));gap:4px 22px}
.dgrid div{display:flex;justify-content:space-between;gap:10px;border-bottom:1px dashed var(--border);padding:3px 0}
.dgrid span:first-child{color:var(--text-secondary)}
.dgrid h3{grid-column:1/-1;font-size:12px;font-weight:620;margin:8px 0 2px;color:var(--text-primary);border:0}
.curve{grid-column:1/-1;margin:2px 0 10px;max-width:980px}
.curve .head{display:flex;gap:22px;flex-wrap:wrap;align-items:baseline;margin-bottom:4px}
.curve .head b{font-size:18px;font-weight:650;font-variant-numeric:tabular-nums} .curve .head span{color:var(--text-secondary);font-size:12.5px}
.curve .note{color:var(--text-secondary);font-size:12px;margin-top:4px}
.prof{grid-column:1/-1;margin:2px 0 10px;max-width:1100px;display:grid;grid-template-columns:minmax(0,3fr) minmax(240px,1fr);gap:18px;align-items:start}
@media (max-width:900px){.prof{grid-template-columns:1fr}}
.prof h4{font-size:12.5px;font-weight:620;margin:0 0 2px} .prof .note{color:var(--text-secondary);font-size:12px;margin-top:4px}
.prof .key{display:flex;gap:14px;flex-wrap:wrap;color:var(--text-secondary);font-size:12px;margin-bottom:4px} .prof .key i{display:inline-block;width:10px;height:10px;border-radius:2px;margin-right:5px;vertical-align:-1px}
label.rate{display:inline-flex;align-items:center;gap:5px;color:var(--text-secondary);font-size:13px}
label.rate input{width:64px;font:inherit;color:var(--text-primary);background:var(--surface-1);border:1px solid var(--border);border-radius:8px;padding:4px 7px}
</style></head>
<body><div class="viz-root">
<header><h1>F-150 Lightning: trips and charges</h1><span class="sub" id="asof"></span>
<div class="controls"><button id="unsample" type="button" hidden title="Delete the made-up sample long trip (its trips and charges)">Remove sample</button><a href="journeys" style="color:var(--series-1);text-decoration:none;font-weight:600">Long trips</a><select id="range" aria-label="Date range"><option value="0">All time</option><option value="7">Last 7 days</option><option value="30">Last 30 days</option><option value="90">Last 90 days</option></select>
<span id="rates" style="display:contents"></span>
<button id="theme" title="Light / dark">Theme</button></div></header>
<div id="app"></div>
<div class="tip" id="tip"></div>
</div>
<script>
const KM=0.621371, F=c=>c*9/5+32;
const $=s=>document.querySelector(s), tip=$('#tip');
const fmt=(v,d=1)=>v==null||!isFinite(v)?'\u2014':v.toLocaleString(undefined,{minimumFractionDigits:d,maximumFractionDigits:d});
const dt=s=>s?new Date(s*1000):null;
const dstr=s=>s?dt(s).toLocaleDateString(undefined,{month:'short',day:'numeric'}):'?';
const tstr=s=>s?dt(s).toLocaleString(undefined,{month:'short',day:'numeric',hour:'numeric',minute:'2-digit'}):'unknown';
const hm=s=>{if(!(s>0))return '\u2014';const mn=Math.round(s/60),h=Math.floor(mn/60),m=mn%60;return h?h+' h '+String(m).padStart(2,'0')+' m':m+' min'};   // whole minutes first: 3 h 59.5 m is 4 h 00 m, not 3 h 60 m
const temp=c=>c==null||c<=-100?null:c;   // the bridge writes -999 for "never read"
const FLAGS=[[1,'power sign unsure'],[2,'power lost mid-record'],[4,'distance disagrees with odometer'],[8,'GPS track cut'],[16,'little power data']];
const HASH=location.hash.slice(1).split(/[&,;]/).filter(Boolean);   // #light, #dark, #open (every detail row), #rates=0.13/0/0.48 (home/work/away) -- e.g. #dark&open
for(const h of HASH)if(h==='light'||h==='dark')document.documentElement.dataset.theme=h;
document.getElementById('theme').onclick=()=>{const r=document.documentElement;const dark=r.dataset.theme?r.dataset.theme==='dark':matchMedia('(prefers-color-scheme: dark)').matches;r.dataset.theme=dark?'light':'dark'};

function trip(d){const x=d.data||{};const odo=x.odo_end_km>=0&&x.odo_start_km>=0?(x.odo_end_km-x.odo_start_km)*KM:null;
  const mi=x.distance_km>0?x.distance_km*KM:odo;const net=(x.kwh_out||0)-(x.kwh_regen||0);
  const counter=x.kwh_remaining_start>=0&&x.kwh_remaining_end>=0?x.kwh_remaining_start-x.kwh_remaining_end:null;
  const ts=temp(x.t_ext_start_c),te=temp(x.t_ext_end_c);
  return {d,mi,odo,net,counter,regenKwh:num(x.kwh_regen),outKwh:num(x.kwh_out),mpk:net>0.05&&mi>0?mi/net:null,whmi:mi>0?net*1000/mi:null,regen:x.kwh_out>0?x.kwh_regen/x.kwh_out:null,
    mph:mi>0&&d.duration_s>0?mi/(d.duration_s/3600):null,tAvg:ts!=null&&te!=null?F((ts+te)/2):ts!=null?F(ts):te!=null?F(te):null,
    distErr:odo>0.5&&mi>0?(mi-odo)/odo:null,energyErr:counter>0.3&&!warmed(x)?(net-counter)/counter:null,energyNA:counter>0.3&&warmed(x),soc:x.soc_start>=0&&x.soc_end>=0?x.soc_start-x.soc_end:null}}
// The truck's "energy remaining" counts what a pack can deliver at its temperature: it rises as a cold pack warms (and falls as it cools), so on a trip where the
// pack temperature changed a lot it is no yardstick for the energy used. 8 C (14 F) or more: the energy check is not given.
const WARM_C=8;
function warmed(x){const a=temp(x.t_pack_start_c),b=temp(x.t_pack_end_c);return a!=null&&b!=null&&Math.abs(b-a)>=WARM_C}
function echeck(t){if(!t.energyNA)return pct(t.energyErr);const x=t.d.data;return `<span class="muted" title="The battery went from ${fmt(F(x.t_pack_start_c),0)} to ${fmt(F(x.t_pack_end_c),0)} \u00b0F. The truck's energy-remaining reading rises as a cold pack warms (a warm pack can deliver more), so it cannot check the energy used on this trip.">n/a</span>`}
// time the battery's thermal mode was heating / cooling it (heat_s, cool_s); records from before those fields: the combined precond_s
function thermalCell(x,what){const h=num(x.heat_s),c=num(x.cool_s);if(h!=null||c!=null){const p=[];if(h>=30)p.push(`heating ${hm(h)}`);if(c>=30)p.push(`cooling ${hm(c)}`);return p.length?p.join(' \u00b7 '):'none'}
  return !('precond_s' in x)?UNK:x.precond_s>0?`<span title="${what}">${hm(x.precond_s)}</span>`:'none'}
const num=v=>typeof v==='number'&&isFinite(v)?v:null;
const rate=k=>num(parseFloat(localStorage.getItem(k)));
const homeKey=n=>n>1?'rateHome'+n:'rateHome';   // home 1 keeps the plain key; a home without its own rate uses home 1's
let HOMES=1;                                      // how many homes the records name (place_n), for the labels and the rate boxes
const RATES={home:n=>rate(homeKey(n||1))??rate('rateHome'),work:()=>rate('rateWork'),away:()=>rate('rateAway')};
const homeName=n=>HOMES>1?'Home '+(n||1):'Home';
function charge(d){const x=d.data||{};const soc=x.soc_start>=0&&x.soc_end>=0?x.soc_end-x.soc_start:null;
  const wall=num(x.kwh_wall),kwh=x.kwh_pack||0,dc=num(x.is_dc);
  const place=num(x.place)!=null?num(x.place):num(x.at_home),pn=num(x.place_n);   // 1 home, 2 work, 0 elsewhere (at_home: the first version, home / away only); place_n: which one
  const billed=wall!=null&&wall>0?wall:kwh,r=place===2?RATES.work():place===0?RATES.away():RATES.home(place===1?pn:1);   // AC: what the station metered; DC: the pack's figure (the station bills a little more)
  const paid=num(x.cost_usd),loss=wall>0.3&&kwh>0?(wall-kwh)/wall:null,log=d.source==='log';   // paid: what the charge log says it cost
  return {d,kwh,counter:x.kwh_by_counter,soc,wall,cond:num(x.session)===1,loss:loss!=null&&loss>=0&&loss<0.6?loss:null,place,dc,log,
    type:dc===1?'DC fast':dc===0?(x.chargers>=2?'AC, 2 chargers':x.chargers===1?'AC, 1 charger':'AC'):'\u2014',
    place:place===1?homeName(pn):place===2?(pn>1?'Work '+pn:'Work'):place===0?(x.station?'Away \u00b7 '+x.station:'Away'):'\u2014',
    cost:paid!=null?paid:r!=null&&billed>0?billed*r:null,costGuess:paid==null&&place==null}}
function flags(d){const out=[];if(d.source==='log')return out;FLAGS.forEach(([b,t])=>{if(d.flags&b)out.push(t)});if(d.truncated&&!(d.flags&2))out.push('cut short');if(d.wall_est)out.push('start time estimated');return out}
function flagCell(d){if(d.sample)return '<span class="flag sample" title="Part of the sample long trip: made up, not recorded. Remove it with the button at the top.">sample</span>';if(d.source==='log')return '<span class="muted" title="Entered from your charge log; the time of day is not known">charge log</span>';const f=flags(d);return f.length?`<span class="flag warn" title="${f.join('; ')}"><i>!</i>${f[0]}${f.length>1?' +'+(f.length-1):''}</span>`:'<span class="flag ok"><i>\u2713</i>ok</span>'}
function pct(v){return v==null?'\u2014':(v>0?'+':'')+fmt(v*100,1)+'%'}

function showTip(e,html){tip.innerHTML=html;tip.style.display='block';const w=tip.offsetWidth,h=tip.offsetHeight;
  let x=e.clientX+14,y=e.clientY+14;if(x+w>innerWidth-8)x=e.clientX-w-14;if(y+h>innerHeight-8)y=e.clientY-h-14;tip.style.left=x+'px';tip.style.top=y+'px'}
function hideTip(){tip.style.display='none'}
function niceMax(v){if(!(v>0))return 1;const p=Math.pow(10,Math.floor(Math.log10(v)));for(const m of[1,1.5,2,2.5,3,4,5,6,8,10])if(m*p>=v)return m*p;return 10*p}
function ticks(lo,hi,n=4){const s=niceMax((hi-lo)/n),a=[];for(let v=Math.ceil(lo/s)*s;v<=hi+1e-9;v+=s)a.push(+v.toFixed(6));return a}

// bars: one per trip, mi/kWh, newest on the right; dashed line = the distance-weighted average
function barChart(el,T,avg){const W=el.clientWidth||600,H=230,m={l:40,r:12,t:12,b:34},pw=W-m.l-m.r,ph=H-m.t-m.b;
  const ymax=niceMax(Math.max(...T.map(t=>t.mpk||0),avg||0)*1.1),Y=v=>m.t+ph-(v/ymax)*ph,slot=pw/T.length,bw=Math.max(4,Math.min(48,slot-2*Math.max(2,slot*.18)));
  let s=`<svg viewBox="0 0 ${W} ${H}" height="${H}" role="img" aria-label="Efficiency per trip, miles per kWh">`;
  ticks(0,ymax).forEach(v=>{s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${Y(v)}" y2="${Y(v)}" stroke="var(--grid)"/><text x="${m.l-8}" y="${Y(v)+4}" text-anchor="end">${fmt(v,v%1?1:0)}</text>`});
  T.forEach((t,i)=>{const cx=m.l+slot*(i+.5),x=cx-bw/2;
    if(t.mpk!=null){const y=Y(t.mpk),h=m.t+ph-y,r=Math.min(4,bw/2,h);
      s+=`<path d="M${x},${m.t+ph}V${y+r}Q${x},${y} ${x+r},${y}H${x+bw-r}Q${x+bw},${y} ${x+bw},${y+r}V${m.t+ph}Z" fill="var(--series-1)"/>`}
    if(T.length<=16||i%Math.ceil(T.length/16)===0)s+=`<text x="${cx}" y="${H-m.b+16}" text-anchor="middle">${dstr(t.d.wall_start)}</text>`;
    s+=`<rect data-i="${i}" x="${m.l+slot*i}" y="${m.t}" width="${slot}" height="${ph}" fill="transparent"/>`});
  if(avg){const y=Y(avg);s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${y}" y2="${y}" stroke="var(--text-secondary)" stroke-width="1.5" stroke-dasharray="5 4"/>
    <text x="${W-m.r}" y="${y-6}" text-anchor="end" style="fill:var(--text-primary)">average ${fmt(avg,2)}</text>`}
  s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${m.t+ph}" y2="${m.t+ph}" stroke="var(--text-secondary)"/></svg>`;el.innerHTML=s;
  el.querySelectorAll('rect[data-i]').forEach(r=>{const t=T[+r.dataset.i];r.onmousemove=e=>showTip(e,`<b>${tstr(t.d.wall_start)}</b><br>${fmt(t.mpk,2)} mi/kWh \u00b7 ${fmt(t.whmi,0)} Wh/mi<br>${fmt(t.mi,1)} mi, ${fmt(t.net,1)} kWh net${t.tAvg!=null?'<br>'+fmt(t.tAvg,0)+' \u00b0F outside':''}`);r.onmouseleave=hideTip})}

// scatter: Wh/mi against the average outside temperature; dot area grows with the trip's distance
function scatter(el,T){const P=T.filter(t=>t.whmi!=null&&t.tAvg!=null);if(!P.length){el.innerHTML='<div class="empty">No trips with an outside temperature yet</div>';return}
  const W=el.clientWidth||600,H=230,m={l:44,r:14,t:12,b:34},pw=W-m.l-m.r,ph=H-m.t-m.b;
  let tlo=Math.min(...P.map(p=>p.tAvg)),thi=Math.max(...P.map(p=>p.tAvg));if(thi-tlo<20){const c=(tlo+thi)/2;tlo=c-10;thi=c+10}tlo=Math.floor(tlo/10)*10;thi=Math.ceil(thi/10)*10;
  const ymax=niceMax(Math.max(...P.map(p=>p.whmi))*1.1),X=v=>m.l+(v-tlo)/(thi-tlo)*pw,Y=v=>m.t+ph-(v/ymax)*ph,maxMi=Math.max(...P.map(p=>p.mi));
  let s=`<svg viewBox="0 0 ${W} ${H}" height="${H}" role="img" aria-label="Wh per mile against outside temperature">`;
  ticks(0,ymax).forEach(v=>{s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${Y(v)}" y2="${Y(v)}" stroke="var(--grid)"/><text x="${m.l-8}" y="${Y(v)+4}" text-anchor="end">${fmt(v,0)}</text>`});
  ticks(tlo,thi,5).forEach(v=>{s+=`<text x="${X(v)}" y="${H-m.b+16}" text-anchor="middle">${fmt(v,0)}\u00b0F</text>`});
  s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${m.t+ph}" y2="${m.t+ph}" stroke="var(--text-secondary)"/>`;
  P.forEach((p,i)=>{const r=4+8*Math.sqrt(p.mi/maxMi);s+=`<circle cx="${X(p.tAvg)}" cy="${Y(p.whmi)}" r="${r}" fill="var(--series-1)" fill-opacity=".85" stroke="var(--surface-1)" stroke-width="2"/>
    <circle data-i="${i}" cx="${X(p.tAvg)}" cy="${Y(p.whmi)}" r="${Math.max(r,12)}" fill="transparent"/>`});
  el.innerHTML=s+'</svg>';
  el.querySelectorAll('circle[data-i]').forEach(c=>{const p=P[+c.dataset.i];c.onmousemove=e=>showTip(e,`<b>${tstr(p.d.wall_start)}</b><br>${fmt(p.whmi,0)} Wh/mi at ${fmt(p.tAvg,0)} \u00b0F<br>${fmt(p.mi,1)} mi`);c.onmouseleave=hideTip})}

const OPEN=new Set();   // detail rows left open across the minute refresh
const ft=m=>m==null?null:m*3.28084, mi=km=>km==null?null:km*KM;
const UNK='<span class="muted">not recorded</span>';
function kv(rows,old){   // old: a record from before the bridge measured the detail; show what it has, not a wall of "not recorded"
  if(old){rows=rows.filter(r=>r.length===1||r[1]!==UNK);rows=rows.filter((r,i)=>r.length>1||(rows[i+1]&&rows[i+1].length>1))}
  return (old?'<div style="grid-column:1/-1;border:0" class="muted">Recorded before the bridge kept these details: only what it had is shown.</div>':'')+rows.map(r=>r.length===1?`<h3>${r[0]}</h3>`:`<div><span>${r[0]}</span><span>${r[1]}</span></div>`).join('')}
function tempPair(a,b){a=temp(a);b=temp(b);return a==null&&b==null?'\u2014':`${a!=null?fmt(F(a),0):'\u2014'} \u2192 ${b!=null?fmt(F(b),0):'\u2014'} \u00b0F`}
// the coolant heater's energy over a record (48DE): null = never read (older records, or no OBD), 0 = it never ran
function heaterCell(x,net){const h=num(x.kwh_heater);if(h==null)return UNK;if(h<0.005)return 'off';return fmt(h,2)+' kWh'+(net>0.1?` <span class="muted" title="of the trip's net energy">(${fmt(h/net*100,0)}%)</span>`:'')}
// The trip profile: one point per ~10 s (power, speed, altitude, outside temperature, heater), drawn as small multiples on one time axis (one unit per
// panel: no second axis), with one crosshair across them; beside it, consumption by speed band from the same points.
function profileHtml(t){const x=t.d.data,cv=x.curve;
  if(!cv||!cv.points||cv.points.length<3)return `<div class="prof"><div class="note">No profile for this trip: recorded before the bridge kept one${(x.coverage||0)<0.1&&cv?', or the truck gave no power readings':''}.</div></div>`;
  return `<div class="prof" data-profile="${t.d.id}"><div><h4>Over the trip</h4><div class="key"></div><div class="svg"></div><div class="note"></div></div><div><h4>Consumption by speed</h4><div class="note" style="margin:0 0 6px">Wh per mile in each speed range; the label under a bar is the distance driven in it</div><div class="bands"></div></div></div>`}
function profilePoints(d){const x=d.data,cols=x.curve.columns,ix=k=>cols.indexOf(k),g=(p,k)=>{const i=ix(k);return i<0||p[i]==null?null:p[i]};
  return x.curve.points.map(p=>({t:g(p,'t_s'),kw:g(p,'kw'),kwh:g(p,'kwh'),soc:g(p,'soc'),mph:g(p,'kph')!=null?g(p,'kph')*KM:null,ft:g(p,'alt_m')!=null?ft(g(p,'alt_m')):null,
    tf:temp(g(p,'t_ext_c'))!=null?F(g(p,'t_ext_c')):null,htr:g(p,'heater_kw'),heat:g(p,'heat_f'),cool:g(p,'cool_f')}))}
function drawProfile(el,d){const P=profilePoints(d),box=el.querySelector('.svg'),W=box.clientWidth||760,m={l:46,r:14},pw=W-m.l-m.r,PH=82,GAP=34,id='p'+d.id.replace(/\W/g,'');
  const has=k=>P.some(p=>p[k]!=null),span=k=>{const v=P.map(p=>p[k]).filter(v=>v!=null);return v.length?Math.max(...v)-Math.min(...v):0};
  const panels=[{k:'kw',name:'Power',u:'kW',d:0,signed:true},{k:'mph',name:'Speed',u:'mph',d:0,zero:true}];
  if(has('ft')&&span('ft')>=15)panels.push({k:'ft',name:'Elevation',u:'ft',d:0});
  if(has('tf')&&span('tf')>=2)panels.push({k:'tf',name:'Outside',u:'\u00b0F',d:0});
  const thm=P.some(p=>p.heat>=0.5||p.cool>=0.5);
  if(P.some(p=>p.htr>0.05)||thm)panels.push({k:'htr',name:'Coolant heater',u:'kW'+(thm?'  \u00b7  shaded: battery mode HEAT (red) or cooling (teal)':''),d:1,zero:true});
  const tmax=Math.max(60,P[P.length-1].t),X=t=>m.l+t/tmax*pw,H=panels.length*(PH+GAP)+26;
  const gaps=P.slice(1).map((p,i)=>p.t-P[i].t).sort((a,b)=>a-b),gapmin=Math.max(45,3*(gaps[Math.floor(gaps.length/2)]||10));
  const step=[60,120,300,600,900,1800,3600,7200].find(s=>tmax/s<=8)||7200,tl=s=>{const mn=Math.round(s/60);return mn<60?mn+' min':mn%60?Math.floor(mn/60)+' h '+mn%60:mn/60+' h'};
  let s=`<svg viewBox="0 0 ${W} ${H}" height="${H}" role="img" aria-label="Trip profile: power, speed and conditions over time"><defs>`;
  panels.forEach((pn,i)=>{const top=i*(PH+GAP)+14,v=P.map(p=>p[pn.k]).filter(v=>v!=null);let lo=Math.min(...v),hi=Math.max(...v);
    if(pn.signed){hi=niceMax(Math.max(hi,1)*1.05);lo=lo<0?-niceMax(-lo*1.1):0}else if(pn.zero){lo=0;hi=niceMax(Math.max(hi,pn.k==='htr'?1:10)*1.05)}
    else{const pad=Math.max((hi-lo)*.12,pn.k==='ft'?20:2);lo-=pad;hi+=pad;const st=niceMax((hi-lo)/3);lo=Math.floor(lo/st)*st;hi=Math.ceil(hi/st)*st}
    Object.assign(pn,{top,lo,hi,Y:v=>top+(hi-v)/(hi-lo)*PH});
    if(pn.signed)s+=`<clipPath id="${id}a"><rect x="0" y="0" width="${W}" height="${pn.Y(0)}"/></clipPath><clipPath id="${id}b"><rect x="0" y="${pn.Y(0)}" width="${W}" height="${H}"/></clipPath>`});
  s+='</defs>';
  for(let t=0;t<=tmax;t+=step)s+=`<text x="${Math.min(X(t),W-m.r-20)}" y="${H-6}" text-anchor="${t?'middle':'start'}">${t?tl(t):'0'}</text>`;
  panels.forEach(pn=>{const{top,lo,hi,Y}=pn;
    ticks(lo,hi,2).forEach(v=>{s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${Y(v)}" y2="${Y(v)}" stroke="var(--grid)"/><text x="${m.l-8}" y="${Y(v)+4}" text-anchor="end">${fmt(v,0)}</text>`});
    s+=`<text x="${m.l}" y="${top-4}" style="fill:var(--text-primary);font-weight:600">${pn.name}<tspan style="fill:var(--text-secondary);font-weight:400"> ${pn.u}${pn.signed?'  \u00b7  above 0 drawn, below 0 regen':''}</tspan></text>`;
    if(pn.k==='htr')s+=modeShade(P,X,top,PH,gapmin);
    const segs=[];let cur=[];P.forEach((p,i)=>{if(p[pn.k]==null||(i&&p.t-P[i-1].t>gapmin)){if(cur.length>1)segs.push(cur);cur=[]}if(p[pn.k]!=null)cur.push(p)});if(cur.length>1)segs.push(cur);
    const base=pn.signed||pn.zero?Y(Math.max(lo,0)):top+PH;
    segs.forEach(sg=>{const line=sg.map((p,k)=>(k?'L':'M')+X(p.t).toFixed(1)+','+Y(p[pn.k]).toFixed(1)).join(''),area=`${line}L${X(sg[sg.length-1].t).toFixed(1)},${base}L${X(sg[0].t).toFixed(1)},${base}Z`;
      if(pn.signed){s+=`<path d="${area}" fill="var(--series-1)" fill-opacity=".2" clip-path="url(#${id}a)"/><path d="${area}" fill="var(--regen)" fill-opacity=".25" clip-path="url(#${id}b)"/>
        ${heatBand(sg,X,Y)}<path d="${line}" fill="none" stroke="var(--series-1)" stroke-width="2" stroke-linejoin="round" clip-path="url(#${id}a)"/><path d="${line}" fill="none" stroke="var(--regen)" stroke-width="2" stroke-linejoin="round" clip-path="url(#${id}b)"/>`}
      else{const c=pn.k==='ft'?'var(--text-secondary)':pn.k==='htr'?'var(--heater)':'var(--series-1)';s+=(pn.k==='ft'||pn.k==='htr'?`<path d="${area}" fill="${c}" fill-opacity="${pn.k==='ft'?.14:.2}"/>`:'')+`<path d="${line}" fill="none" stroke="${c}" stroke-width="2" stroke-linejoin="round"/>`}});
    s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${base}" y2="${base}" stroke="var(--text-secondary)"/><circle class="dot" data-k="${pn.k}" r="4" fill="var(--series-1)" stroke="var(--surface-1)" stroke-width="2" visibility="hidden"/>`});
  s+=`<line class="xh" x1="0" x2="0" y1="10" y2="${H-24}" stroke="var(--text-secondary)" visibility="hidden"/><rect class="hit" x="${m.l}" y="0" width="${pw}" height="${H-20}" fill="transparent"/></svg>`;
  box.innerHTML=s;
  el.querySelector('.key').innerHTML=`<span>Power:</span><span><i style="background:var(--series-1)"></i>drawn from the battery</span><span><i style="background:var(--regen)"></i>regen (recovered)</span>${P.some(p=>p.htr>0.05)?'<span><i style="background:var(--heater)"></i>of that, the coolant heater</span>':''}`;
  const gapNote=P.slice(1).some((p,i)=>p.t-P[i].t>gapmin);
  el.querySelector('.note').textContent=`One point about every ${Math.round(gaps[Math.floor(gaps.length/2)]||10)} s, each the average over the seconds before it.`+(gapNote?' Breaks in a line: no power readings then.':'')+(!panels.some(p=>p.k==='ft')&&has('ft')?' Elevation hardly changed.':'')+(!has('ft')?' No elevation: no GPS, or location is off (include_track=0).':'');
  const svg=box.querySelector('svg'),xh=svg.querySelector('.xh'),hit=svg.querySelector('.hit'),dots=[...svg.querySelectorAll('.dot')];
  hit.onmousemove=e=>{const r=svg.getBoundingClientRect(),t=((e.clientX-r.left)*W/r.width-m.l)/pw*tmax;let k=0;for(let i=1;i<P.length;i++)if(Math.abs(P[i].t-t)<Math.abs(P[k].t-t))k=i;const p=P[k];
    xh.setAttribute('x1',X(p.t));xh.setAttribute('x2',X(p.t));xh.setAttribute('visibility','visible');
    dots.forEach(dt=>{const pn=panels.find(q=>q.k===dt.dataset.k),v=p[pn.k];if(v==null){dt.setAttribute('visibility','hidden');return}dt.setAttribute('cx',X(p.t));dt.setAttribute('cy',pn.Y(v));dt.setAttribute('fill',pn.signed&&v<0?'var(--regen)':pn.k==='htr'?'var(--heater)':pn.k==='ft'?'var(--text-secondary)':'var(--series-1)');dt.setAttribute('visibility','visible')});
    const when=d.wall_start?dt(d.wall_start+p.t).toLocaleTimeString(undefined,{hour:'numeric',minute:'2-digit'})+' \u00b7 ':'',whmi=p.mph>3&&p.kw!=null?p.kw*1000/p.mph:null;
    showTip(e,`<b>${when}${tl(p.t)} in</b><br>${p.kw!=null?(p.kw<0?fmt(-p.kw,1)+' kW regen':fmt(p.kw,1)+' kW from the battery'):''}${p.mph!=null?'<br>'+fmt(p.mph,0)+' mph':''}${whmi!=null?' \u00b7 '+fmt(whmi,0)+' Wh/mi':''}${p.ft!=null?'<br>'+fmt(p.ft,0)+' ft':''}${p.tf!=null?'<br>'+fmt(p.tf,0)+' \u00b0F outside':''}${p.htr>0.05?'<br>heater '+fmt(p.htr,1)+' kW':''}${p.heat>=0.5?'<br>battery mode: HEAT':p.cool>=0.5?'<br>battery mode: cooling':''}${p.kwh!=null?'<br>'+fmt(p.kwh,2)+' kWh net so far':''}${p.soc!=null?' \u00b7 battery '+fmt(p.soc,0)+'%':''}`)};
  hit.onmouseleave=()=>{hideTip();xh.setAttribute('visibility','hidden');dots.forEach(dt=>dt.setAttribute('visibility','hidden'))};
  drawBands(el.querySelector('.bands'),P,gapmin)}
// the battery's thermal mode behind the heater panel: each interval (from the point before to this point) the mode was HEAT (red) or cooling (teal) for half of it or more
function modeShade(P,X,top,PH,gapmin){let out='';for(let i=1;i<P.length;i++){const p=P[i],a=P[i-1];if(p.t-a.t>gapmin)continue;const c=p.heat>=0.5?'var(--heater)':p.cool>=0.5?'var(--cool)':null;
    if(c)out+=`<rect x="${X(a.t).toFixed(1)}" y="${top}" width="${Math.max(0.5,X(p.t)-X(a.t)).toFixed(1)}" height="${PH}" fill="${c}" fill-opacity=".13"/>`}return out}
// the coolant heater's part of the power drawn: a red band from 0 up to the heater's kW (never above the total), only where it ran
function heatBand(sg,X,Y){let out='',run=[];const flush=()=>{if(run.length>1){const top=run.map((p,k)=>(k?'L':'M')+X(p.t).toFixed(1)+','+Y(Math.min(Math.max(p.kw,0),p.htr)).toFixed(1)).join('');
    out+=`<path d="${top}L${X(run[run.length-1].t).toFixed(1)},${Y(0)}L${X(run[0].t).toFixed(1)},${Y(0)}Z" fill="var(--heater)" fill-opacity=".55"/>`}run=[]};
  sg.forEach(p=>{if(p.htr>0.05&&p.kw>0)run.push(p);else flush()});flush();return out}
// consumption by speed band: the energy and distance of each interval (from one point to the next) added up per band
const BANDS=[[0,25,'under 25'],[25,40,'25\u201340'],[40,55,'40\u201355'],[55,65,'55\u201365'],[65,75,'65\u201375'],[75,1e9,'75+']];
function drawBands(el,P,gapmin){const B=BANDS.map(b=>({lab:b[2],lo:b[0],hi:b[1],wh:0,mi:0,s:0}));
  for(let i=1;i<P.length;i++){const p=P[i],dtt=p.t-P[i-1].t;if(dtt<=0||dtt>gapmin||p.mph==null||p.kw==null)continue;const b=B.find(b=>p.mph>=b.lo&&p.mph<b.hi);b.wh+=p.kw*1000*dtt/3600;b.mi+=p.mph*dtt/3600;b.s+=dtt}
  const S=B.filter(b=>b.mi>=0.3);if(!S.length){el.innerHTML='<div class="empty" style="padding:20px">Too little driving to compare speeds</div>';return}
  S.forEach(b=>b.v=b.wh/b.mi);
  const W=el.clientWidth||300,H=200,m={l:40,r:8,t:16,b:38},pw=W-m.l-m.r,ph=H-m.t-m.b,ymax=niceMax(Math.max(...S.map(b=>b.v),1)*1.12),Y=v=>m.t+ph-Math.max(0,v)/ymax*ph,slot=pw/S.length,bw=Math.min(44,slot*.62);
  let s=`<svg viewBox="0 0 ${W} ${H}" height="${H}" role="img" aria-label="Wh per mile by speed range">`;
  ticks(0,ymax,3).forEach(v=>{s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${Y(v)}" y2="${Y(v)}" stroke="var(--grid)"/><text x="${m.l-8}" y="${Y(v)+4}" text-anchor="end">${fmt(v,0)}</text>`});
  S.forEach((b,i)=>{const cx=m.l+slot*(i+.5),x=cx-bw/2,y=Y(b.v),h=m.t+ph-y,r=Math.min(4,bw/2,h);
    if(h>0)s+=`<path d="M${x},${m.t+ph}V${y+r}Q${x},${y} ${x+r},${y}H${x+bw-r}Q${x+bw},${y} ${x+bw},${y+r}V${m.t+ph}Z" fill="var(--series-1)"/>`;
    s+=`<text x="${cx}" y="${y-5}" text-anchor="middle" style="fill:var(--text-primary)">${fmt(b.v,0)}</text><text x="${cx}" y="${H-m.b+15}" text-anchor="middle">${b.lab}</text><text x="${cx}" y="${H-m.b+29}" text-anchor="middle">${fmt(b.mi,1)} mi</text>
      <rect data-i="${i}" x="${m.l+slot*i}" y="${m.t}" width="${slot}" height="${ph}" fill="transparent"/>`});
  s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${m.t+ph}" y2="${m.t+ph}" stroke="var(--text-secondary)"/><text x="${m.l}" y="${m.t-5}">Wh/mi</text></svg>`;el.innerHTML=s;
  el.querySelectorAll('rect[data-i]').forEach(r=>{const b=S[+r.dataset.i];r.onmousemove=e=>showTip(e,`<b>${b.lab} mph</b><br>${fmt(b.v,0)} Wh/mi \u00b7 ${fmt(b.v>0?1000/b.v:null,2)} mi/kWh<br>${fmt(b.mi,1)} mi in ${hm(b.s)}, ${fmt(b.wh/1000,2)} kWh net`);r.onmouseleave=hideTip})}
function tripDetail(t){const x=t.d.data,dur=t.d.duration_s||0,mv=num(x.moving_s),fast=num(x.fast_s),rs=num(x.range_start_km),re=num(x.range_end_km);
  const used=rs!=null&&re!=null?mi(rs-re):null,unk=UNK,n=(v,d,u)=>v==null?unk:fmt(v,d)+(u?' '+u:'');
  return kv([['Driving'],['Moving',mv==null?unk:hm(mv)],['Stopped with the truck on',mv==null?unk:hm(Math.max(0,dur-mv))],['Average while moving',mv>0?fmt(t.mi/(mv/3600),0)+' mph':unk],
    ['At 60 mph or more',fast==null||!(mv>0)?unk:fmt(fast/mv*100,0)+'% of moving time'],['Top speed',fmt(x.max_kph*KM,0)+' mph'],
    ['Climb / descent',num(x.climb_m)==null?unk:`${fmt(ft(x.climb_m),0)} / ${fmt(ft(x.descent_m),0)} ft`],
    ['Energy'],['Drawn from the battery',n(t.outKwh,1,'kWh')],['Regen recovered',t.regen!=null?`${fmt(t.regenKwh,1)} kWh <span class="muted" title="of the energy drawn from the battery">(${fmt(t.regen*100,0)}%)</span>`:unk],
    ['Net used',n(t.net,1,'kWh')],['Used while stopped',n(num(x.kwh_stopped),2,'kWh')],['Peak power',n(num(x.peak_kw),0,'kW')],['Peak regen',n(num(x.peak_regen_kw),0,'kW')],
    ['Coolant heater',heaterCell(x,t.net)],['Battery heating / cooling',thermalCell(x,"Time the battery's thermal mode was heating (or cooling) it while driving")],
    ['Checks'],['Bridge distance',n(t.mi,1,'mi')],['Odometer',t.odo!=null?`${fmt(t.odo,1)} mi <span class="muted">(${pct(t.distErr)})</span>`:unk],
    ['Bridge energy (net)',n(t.net,1,'kWh')],['Truck energy counter',t.counter!=null?`${fmt(t.counter,1)} kWh <span class="muted">(${echeck(t)})</span>`:unk],
    ['Battery'],['Pack temperature',tempPair(x.t_pack_start_c,x.t_pack_end_c)],['Pack coldest / warmest',`${temp(x.t_pack_min_c)!=null?fmt(F(x.t_pack_min_c),0):'\u2014'} / ${temp(x.t_pack_max_c)!=null?fmt(F(x.t_pack_max_c),0):'\u2014'} \u00b0F`],
    ['Lowest module voltage',n(num(x.cell_v_min),3,'V')],['Widest module gap',n(num(x.cell_delta_max_mv),0,'mV')],['Module SOC spread at end',n(num(x.soc_spread_end),2,'%')],['Lowest 12 V',n(num(x.lv_v_min),1,'V')],
    ['Truck range estimate'],['Start \u2192 end',rs==null?unk:`${fmt(mi(rs),0)} \u2192 ${fmt(mi(re),0)} mi`],['Estimate used vs driven',used==null?unk:`${fmt(used,0)} vs ${fmt(t.mi,0)} mi`],
    ['Driven per estimated mile',used>0.5?fmt(t.mi/used*100,0)+'%':unk],
    ['Weather'],['Outside, average',temp(x.t_ext_avg_c)!=null?fmt(F(x.t_ext_avg_c),0)+' \u00b0F':unk],['Outside, start \u2192 end',tempPair(x.t_ext_start_c,x.t_ext_end_c)]],!('moving_s' in x))}
function logDetail(c){const x=c.d.data,odo=x.odo_start_km>0?x.odo_start_km*KM:null,price=num(x.price_kwh)||(c.cost>0&&x.kwh_billed>0?c.cost/x.kwh_billed:null);
  return kv([['From your charge log'],['Station',x.station||'\u2014'],['Odometer',odo!=null?fmt(odo,1)+' mi':'\u2014'],['Battery',`${fmt(x.soc_start,0)} \u2192 ${fmt(x.soc_end,0)}%`],
    ['Energy'],['Billed by the station',fmt(x.kwh_billed,2)+' kWh'],['Into the pack',c.kwh>0?fmt(c.kwh,1)+' kWh':'\u2014'],['Lost in charging',c.loss!=null?fmt(c.loss*100,1)+'%':'\u2014'],
    ['Time and cost'],['Charging',hm(x.charge_s)],['Average power',x.avg_kw>0?fmt(x.avg_kw,1)+' kW':'\u2014'],['Price',price!=null?'$'+fmt(price,2)+' / kWh':'\u2014'],
    ['Paid',c.cost!=null?(c.cost>0?'$'+fmt(c.cost,2):'free'):'\u2014']])}
// The charge curve: power into the pack over the session (one axis, kW), its average dashed, the energy delivered in the header and in the hover readout.
// A stretch without data (the truck stops answering once it is locked) is a shaded band; a stretch estimated at the rate before it went quiet is dashed.
function curveHtml(c){const x=c.d.data,cv=x.curve;
  if(!cv||!cv.points||cv.points.length<2)return `<div class="curve"><div class="note">${(x.coverage||0)<0.05?'No charge curve: the truck did not answer during this charge (it stops once the truck is locked).':'No charge curve for this charge: recorded before the bridge kept one.'}</div></div>`;
  if(c.cond)return `<div class="curve" data-curve="${c.d.id}"><div class="head"><div><b>${c.wall!=null?fmt(c.wall,2):'\u2014'}</b> <span>kWh from the station</span></div><div><b>${num(x.kwh_heater)!=null?fmt(x.kwh_heater,2):'\u2014'}</b> <span>kWh coolant heater</span></div><div><b>${fmt(c.kwh,2)}</b> <span>kWh into the pack</span></div></div><div class="svg"></div><div class="note"></div></div>`;
  return `<div class="curve" data-curve="${c.d.id}"><div class="head"><div><b>${fmt(c.kwh,1)}</b> <span>kWh delivered</span></div><div><b>${fmt(x.avg_kw,1)}</b> <span>kW average</span></div><div><b>${fmt(x.peak_kw,1)}</b> <span>kW peak</span></div></div><div class="svg"></div><div class="note"></div></div>`}
function drawCurve(el,d){const x=d.data,cols=x.curve.columns,ix=k=>cols.indexOf(k);
  const P=x.curve.points.map(p=>({t:p[ix('t_s')],kw:p[ix('kw')],soc:p[ix('soc')],kwh:p[ix('kwh')],est:!!p[ix('est')],htr:ix('heater_kw')<0?null:p[ix('heater_kw')]}));
  const hasHtr=P.some(p=>p.htr>0.05);
  const box=el.querySelector('.svg'),W=box.clientWidth||700,H=240,m={l:44,r:14,t:10,b:30},pw=W-m.l-m.r,ph=H-m.t-m.b;
  const gaps=P.slice(1).map((p,i)=>p.t-P[i].t).sort((a,b)=>a-b),gapmin=Math.max(150,3*(gaps[Math.floor(gaps.length/2)]||30));
  const isGap=i=>!(P[i].est&&P[i-1].est)&&P[i].t-P[i-1].t>gapmin,isEst=i=>P[i].est&&P[i-1].est;
  const kmax=Math.max(1,x.avg_kw||0,...P.map(p=>p.kw),...P.map(p=>p.htr||0)),kmin=Math.min(0,...P.map(p=>p.kw)),ymax=niceMax(kmax*1.08),ymin=kmin<0?-niceMax(-kmin*1.1):0,tmax=Math.max(60,P[P.length-1].t);
  const X=t=>m.l+t/tmax*pw,Y=v=>m.t+(ymax-v)/(ymax-ymin)*ph;
  const step=[300,600,900,1800,3600,7200,10800,14400,21600,28800].find(s=>tmax/s<=6)||28800;
  const tl=s=>{const mn=Math.round(s/60);return mn<60?mn+' min':mn%60?Math.floor(mn/60)+' h '+mn%60:mn/60+' h'};
  let s=`<svg viewBox="0 0 ${W} ${H}" height="${H}" role="img" aria-label="Charge curve: kW into the pack over time">`;
  ticks(ymin,ymax).forEach(v=>{s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${Y(v)}" y2="${Y(v)}" stroke="var(--grid)"/><text x="${m.l-8}" y="${Y(v)+4}" text-anchor="end">${fmt(v,0)}</text>`});
  s+=`<text x="${m.l+6}" y="${m.t+14}">kW</text>`;
  for(let t=0;t<=tmax;t+=step)s+=`<text x="${Math.min(X(t),W-m.r-20)}" y="${H-m.b+18}" text-anchor="${t?'middle':'start'}">${t?tl(t):'0'}</text>`;
  let anyGap=false,anyEst=false;
  for(let i=1;i<P.length;i++)if(isGap(i)){anyGap=true;const x0=X(P[i-1].t),x1=X(P[i].t);
    s+=`<rect x="${x0}" y="${m.t}" width="${Math.max(1,x1-x0)}" height="${ph}" fill="var(--text-secondary)" fill-opacity=".14"/>`;
    if(x1-x0>56)s+=`<text x="${(x0+x1)/2}" y="${m.t+16}" text-anchor="middle">no data</text>`}
  // the measured stretches as filled areas with a 2px line; estimated stretches dashed, no fill
  let seg=[];const flush=()=>{if(seg.length>1){const line=seg.map((p,k)=>(k?'L':'M')+X(p.t).toFixed(1)+','+Y(p.kw).toFixed(1)).join('');
      s+=`<path d="${line}L${X(seg[seg.length-1].t).toFixed(1)},${Y(0)}L${X(seg[0].t).toFixed(1)},${Y(0)}Z" fill="var(--series-1)" fill-opacity=".16"/><path d="${line}" fill="none" stroke="var(--series-1)" stroke-width="2" stroke-linejoin="round"/>`}seg=[]};
  seg=[P[0]];
  for(let i=1;i<P.length;i++){
    if(isGap(i)||isEst(i)){flush();
      if(isEst(i)){anyEst=true;s+=`<line x1="${X(P[i-1].t)}" y1="${Y(P[i-1].kw)}" x2="${X(P[i].t)}" y2="${Y(P[i].kw)}" stroke="var(--series-1)" stroke-width="2" stroke-dasharray="6 5"/>`}
      seg=[P[i]]}
    else seg.push(P[i])}
  flush();
  if(hasHtr){let run=[];const fl=()=>{if(run.length>1)s+=`<path d="${run.map((p,k)=>(k?'L':'M')+X(p.t).toFixed(1)+','+Y(p.htr).toFixed(1)).join('')}" fill="none" stroke="var(--heater)" stroke-width="2" stroke-linejoin="round"/>`;run=[]};
    P.forEach((p,i)=>{if(p.htr==null||(i&&isGap(i)))fl();if(p.htr!=null)run.push(p)});fl()}
  if(x.avg_kw>0){const y=Y(x.avg_kw);s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${y}" y2="${y}" stroke="var(--text-secondary)" stroke-width="1.5" stroke-dasharray="5 4"/><text x="${W-m.r}" y="${y-6}" text-anchor="end" style="fill:var(--text-primary)">average ${fmt(x.avg_kw,1)} kW</text>`}
  s+=`<line x1="${m.l}" x2="${W-m.r}" y1="${Y(0)}" y2="${Y(0)}" stroke="var(--text-secondary)"/><line class="xh" x1="0" x2="0" y1="${m.t}" y2="${m.t+ph}" stroke="var(--text-secondary)" visibility="hidden"/>
    <circle class="dot" r="4" fill="var(--series-1)" stroke="var(--surface-1)" stroke-width="2" visibility="hidden"/><rect class="hit" x="${m.l}" y="${m.t}" width="${pw}" height="${ph}" fill="transparent"/></svg>`;
  box.innerHTML=s;
  el.querySelector('.note').textContent=[hasHtr?'Blue: power into the pack (below 0: drawn from it). Red: the coolant heater.':'',anyGap?'Shaded: no data, the truck stopped answering (it does about 15 minutes after it is locked).':'',anyEst?'Dashed: estimated at the rate measured before the truck went quiet.':''].filter(Boolean).join(' ');
  const svg=box.querySelector('svg'),xh=svg.querySelector('.xh'),dot=svg.querySelector('.dot'),hit=svg.querySelector('.hit');
  hit.onmousemove=e=>{const r=svg.getBoundingClientRect(),t=((e.clientX-r.left)*W/r.width-m.l)/pw*tmax;let k=0;for(let i=1;i<P.length;i++)if(Math.abs(P[i].t-t)<Math.abs(P[k].t-t))k=i;const p=P[k];
    xh.setAttribute('x1',X(p.t));xh.setAttribute('x2',X(p.t));xh.setAttribute('visibility','visible');dot.setAttribute('cx',X(p.t));dot.setAttribute('cy',Y(p.kw));dot.setAttribute('visibility','visible');
    const when=d.wall_start?dt(d.wall_start+p.t).toLocaleTimeString(undefined,{hour:'numeric',minute:'2-digit'})+' \u00b7 ':'';
    showTip(e,`<b>${when}${tl(p.t)} in</b><br>${fmt(p.kw,1)} kW${p.est?' <span class="muted">(estimated)</span>':''}${p.htr!=null?'<br>heater '+fmt(p.htr,1)+' kW':''}<br>${fmt(p.kwh,2)} kWh into the pack so far${p.soc!=null?'<br>battery '+fmt(p.soc,0)+'%':''}`)};
  hit.onmouseleave=()=>{hideTip();xh.setAttribute('visibility','hidden');dot.setAttribute('visibility','hidden')}}
function drawCurves(root){root.querySelectorAll('tr.detail:not([hidden]) .curve[data-curve]').forEach(el=>{const d=ALL.find(r=>r.id===el.dataset.curve);if(d)drawCurve(el,d)});
  root.querySelectorAll('tr.detail:not([hidden]) .prof[data-profile]').forEach(el=>{const d=ALL.find(r=>r.id===el.dataset.profile);if(d)drawProfile(el,d)})}
function chargeDetail(c){if(c.log)return logDetail(c);const x=c.d.data,unk=UNK,acOnly='<span class="muted">AC only</span>',isDc=c.dc===1,n=(v,d,u)=>v==null?unk:fmt(v,d)+(u?' '+u:'');
  return kv([['Energy'],['Into the pack',fmt(c.kwh,2)+' kWh'],['From the station',c.wall!=null?fmt(c.wall,2)+' kWh':c.dc===1?'<span class="muted">not measured on DC</span>':unk],
    ['Lost in charging',c.loss!=null?fmt(c.loss*100,1)+'%':isDc?acOnly:unk],['Truck energy counter',fmt(x.kwh_by_counter,1)+' kWh'],
    ['Power'],['Average / peak',`${fmt(x.avg_kw,1)} / ${fmt(x.peak_kw,1)} kW`],['Station',x.evse_v_avg>0?fmt(x.evse_v_avg,0)+' V':isDc?'DC':'\u2014'],['Amps drawn, average / max',isDc?acOnly:num(x.evse_a_avg)?`${fmt(x.evse_a_avg,0)} / ${fmt(x.evse_a_max,0)} A`:x.evse_a_max>0?`\u2014 / ${fmt(x.evse_a_max,0)} A`:unk],
    ['Amps the station offered',isDc?acOnly:n(num(x.evse_offer_a)||null,0,'A')],['Power started to taper at',c.dc===1?n(num(x.taper_soc),0,'%'):'<span class="muted">DC only</span>'],
    ['Time'],['Charging',hm(x.charge_s)],['Reached the target after',num(x.target_reached_s)!=null?hm(x.target_reached_s):x.soc_target>0?'<span class="muted">did not reach '+fmt(x.soc_target,0)+'%</span>':unk],['Preconditioning',x.precond_s>0?hm(x.precond_s):'none'],['Battery heating / cooling',thermalCell(x,'Time the battery was conditioned while not charging')],['Coolant heater',heaterCell(x,null)],
    ['Battery'],['Pack temperature',tempPair(x.t_pack_start_c,x.t_pack_end_c)],['Pack warmest',temp(x.t_pack_max_c)!=null?fmt(F(x.t_pack_max_c),0)+' \u00b0F':unk],
    ['Lowest module voltage',n(num(x.cell_v_min),3,'V')],['Module SOC spread at end',n(num(x.soc_spread_end),2,'%')],['Lowest 12 V',n(num(x.lv_v_min),1,'V')],
    ['Cost'],['Place',c.place],['Cost',c.cost!=null?'$'+fmt(c.cost,2)+(c.costGuess?' <span class="muted">(home rate: place unknown)</span>':''):'<span class="muted">set the rates at the top</span>']],!('is_dc' in x))}
let ALL=[];
// Month groups: each table's rows under a header per month, with the month's totals; click a header to open or close it. The newest month starts open,
// the others closed; what you open or close is remembered (this browser).
const MSTATE=(()=>{try{return JSON.parse(localStorage.getItem('months')||'{}')}catch(e){return {}}})();   // key -> true open / false closed
function monthOpen(key,newest){return key in MSTATE?MSTATE[key]:newest}
function grouped(tab,rows,ts,sum,cols,rowHtml){const by=new Map();
  for(const r of rows){const t=ts(r),d=new Date((t||0)*1000),k=t?d.getFullYear()+'-'+String(d.getMonth()+1).padStart(2,'0'):'undated';if(!by.has(k))by.set(k,[]);by.get(k).push(r)}
  const months=[...by.keys()],newestYear=months[0].slice(0,4);   // rows come newest first; earlier years fold under a row per year
  let h='',first=true,year=null,yopen=true,ykey='';
  for(const [k,rs] of by){const key=tab+':'+k,y=k.slice(0,4),older=k!=='undated'&&y!==newestYear;
    if(older&&y!==year){year=y;ykey=tab+':'+y;yopen=monthOpen(ykey,false);const all=months.filter(m=>m.startsWith(y)).flatMap(m=>by.get(m));
      h+=`<tr class="mrow yrow${yopen?' open':''}" data-m="${ykey}"><td colspan="${cols}"><span class="caret"></span>${y}<span class="msum">${sum(all)}</span></td></tr>`}
    if(!older){yopen=true;ykey=''}
    const open=monthOpen(key,first),yg=ykey?` data-yg="${ykey}"`:'';first=false;
    const lab=k==='undated'?'No date':new Date(+k.slice(0,4),+k.slice(5)-1,1).toLocaleDateString(undefined,{month:'long',year:'numeric'});
    h+=`<tr class="mrow${open?' open':''}${ykey?' inyear':''}" data-m="${key}"${yg}${yopen?'':' hidden'}><td colspan="${cols}"><span class="caret"></span>${lab}<span class="msum">${sum(rs)}</span></td></tr>`;
    h+=rs.map(rowHtml).join('').replace(/<tr class="(row|detail)/g,m=>`<tr data-mg="${key}"${yg}${open&&yopen?'':' hidden'} class="${m.slice(11)}`)}
  return h}
const plural=(n,w)=>`${n} ${w}${n===1?'':'s'}`;
function tripSum(rs){const mi=rs.reduce((a,t)=>a+(t.mi||0),0),kwh=rs.reduce((a,t)=>a+(t.net||0),0);return `${plural(rs.length,'trip')} \u00b7 ${fmt(mi,0)} mi \u00b7 ${kwh>0?fmt(mi/kwh,2)+' mi/kWh \u00b7 ':''}${fmt(kwh,0)} kWh`}
function chargeSum(rs){const kwh=rs.reduce((a,c)=>a+(c.kwh||0),0),pr=rs.filter(c=>c.cost!=null),cost=pr.reduce((a,c)=>a+c.cost,0),dc=rs.filter(c=>c.dc===1).length;
  return `${plural(rs.length,'charge')}${dc?` (${dc} DC)`:''} \u00b7 ${fmt(kwh,0)} kWh into the pack${pr.length?` \u00b7 $${fmt(cost,2)}${pr.length<rs.length?` for ${pr.length}`:''}`:''}`}
function condSum(rs){const w=rs.reduce((a,c)=>a+(c.wall||0),0);return `${plural(rs.length,'session')} \u00b7 ${fmt(w,1)} kWh from the station`}
function render(){if(HASH.includes('open'))ALL.forEach(d=>OPEN.add(d.id));
  HOMES=Math.max(1,...ALL.filter(d=>d.kind==='charge'&&d.data&&d.data.place===1).map(d=>d.data.place_n||1));buildRates();const days=+$('#range').value,since=days?Date.now()/1000-days*86400:0;
  const recs=ALL.filter(d=>!days||(d.wall_start||0)>=since),T=recs.filter(d=>d.kind==='trip').map(trip),CA=recs.filter(d=>d.kind==='charge').map(charge),C=CA.filter(c=>!c.cond),K=CA.filter(c=>c.cond);
  const app=$('#app');if(!recs.length){app.innerHTML='<div class="card empty">No trips or charges in this range yet.</div>';return}
  const miles=T.reduce((a,t)=>a+(t.mi||0),0),net=T.reduce((a,t)=>a+(t.net>0?t.net:0),0),regen=T.reduce((a,t)=>a+(t.d.data.kwh_regen||0),0),out=T.reduce((a,t)=>a+(t.d.data.kwh_out||0),0);
  const added=C.reduce((a,c)=>a+c.kwh,0),drive=T.reduce((a,t)=>a+(t.d.duration_s||0),0),avg=net>0?miles/net:null;
  const costed=C.filter(c=>c.cost!=null),cost=costed.reduce((a,c)=>a+c.cost,0),costKwh=costed.reduce((a,c)=>a+c.kwh,0);
  const perMile=costKwh>0&&avg?cost/costKwh/avg:RATES.home()!=null&&avg?RATES.home()/avg:null;   // what a mile costs at what the pack actually took in
  const tiles=[['Distance',fmt(miles,0),'mi',`${T.length} trip${T.length===1?'':'s'}, ${hm(drive)} driving`],['Efficiency',fmt(avg,2),'mi/kWh',net>0?fmt(net*1000/miles,0)+' Wh/mi, all trips':''],
    ['Energy used',fmt(net,1),'kWh',`net of ${fmt(regen,1)} kWh regen`],['Regen recovered',out>0?fmt(regen/out*100,0):'\u2014','%','of the energy the motors drew'],
    ['Charged',fmt(added,1),'kWh',`${C.length} session${C.length===1?'':'s'} (into the pack)`],
    ['Charging cost',costed.length?'$'+fmt(cost,2):'\u2014','',costed.length?`${costed.length} of ${C.length} sessions priced`:'set the rates at the top'],
    ['Cost per mile',perMile!=null?'$'+fmt(perMile,3):'\u2014','',perMile!=null?(costKwh>0?'from what charging cost':'at the home rate'):'set the rates at the top']];
  let h='<div class="tiles">'+tiles.map(([k,v,u,n])=>`<div class="tile"><div class="k">${k}</div><div class="v">${v}<span class="u">${u}</span></div><div class="n">${n}</div></div>`).join('')+'</div>';
  h+=`<div class="grid2"><div class="card"><h2>Efficiency per trip</h2><div class="sub">mi/kWh, oldest left${T.length>60?`; the newest 60 of ${T.length} trips`:''}; dashed line is the average over all ${T.length>60?'the':'these'} miles</div><div id="bars"></div></div>
    <div class="card"><h2>Consumption vs outside temperature</h2><div class="sub">Wh/mi against the trip's average outside temperature; bigger dot, longer trip</div><div id="scat"></div></div></div>`;
  h+=`<div class="card" style="margin-bottom:16px"><h2>Trips</h2><div class="sub">Newest first; click a trip for its detail. The two checks compare the bridge's own measurement with the truck's: <b>Odometer check</b> is the distance the bridge added up from speed and time against the odometer's change; <b>Energy check</b> is the net kWh the bridge measured leaving the battery (pack volts \u00d7 amps, minus regen) against the drop in the truck's own "energy remaining" reading. +2% means the bridge counted 2% more than the truck; within a few % on a longer trip is normal. It shows n/a when the battery warmed or cooled by 14 \u00b0F or more: the truck's reading rises as a cold pack warms, so it is no yardstick then.</div><div class="scroll"><table><thead><tr>
    <th>Start</th><th>Duration</th><th>Distance</th><th>Avg speed</th><th>Climb</th><th>mi/kWh</th><th>Wh/mi</th><th>Net kWh</th><th title="Energy recovered by regenerative braking, and that as a share of what was drawn from the battery">Regen</th><th>Battery</th><th>Outside</th><th title="Bridge distance (speed \u00d7 time) against the odometer's change; + = the bridge counted more">Odometer check</th><th title="Net kWh the bridge measured from the battery against the drop in the truck's energy-remaining reading; + = the bridge counted more">Energy check</th><th>Ended</th><th>Data</th></tr></thead><tbody>`;
  h+=grouped('trips',[...T].reverse(),t=>t.d.wall_start,tripSum,15,t=>{const x=t.d.data,id=t.d.id,open=OPEN.has(id),mv=num(x.moving_s),ta=temp(x.t_ext_avg_c);
    return `<tr class="row${open?' open':''}" data-id="${id}"><td>${tstr(t.d.wall_start)}</td><td>${hm(t.d.duration_s)}</td><td>${fmt(t.mi,1)} mi</td>
    <td>${fmt(mv>0?t.mi/(mv/3600):t.mph,0)} mph</td><td>${num(x.climb_m)!=null?fmt(ft(x.climb_m),0)+' ft':'\u2014'}</td><td><b>${fmt(t.mpk,2)}</b></td><td>${fmt(t.whmi,0)}</td><td>${fmt(t.net,1)}</td><td>${t.regen!=null?fmt(t.regenKwh,1)+' kWh <span class="muted">'+fmt(t.regen*100,0)+'%</span>':'\u2014'}</td>
    <td>${fmt(x.soc_start,0)} \u2192 ${fmt(x.soc_end,0)}%</td><td>${ta!=null?fmt(F(ta),0)+' \u00b0F avg':tempPair(x.t_ext_start_c,x.t_ext_end_c)}</td>
    <td>${pct(t.distErr)}</td><td>${echeck(t)}</td><td class="muted">${t.d.end_reason||''}</td><td>${flagCell(t.d)}</td></tr>
    <tr class="detail" data-for="${id}"${open?'':' hidden'}><td colspan="15">${profileHtml(t)}<div class="dgrid">${tripDetail(t)}</div></td></tr>`});
  h+='</tbody></table></div></div>';
  h+=`<div class="card"><h2>Charges</h2><div class="sub">Newest first; click a session for its detail. kWh is the energy into the pack; "from station" is what the onboard chargers drew (AC only). Sessions from your charge log show what you paid; the rate boxes price the rest.</div><div class="scroll"><table><thead><tr>
    <th>Start</th><th>Type</th><th>Place</th><th>Duration</th><th>kWh into pack</th><th>From station</th><th>Loss</th><th>Battery</th><th>Avg kW</th><th>Peak kW</th><th>Cost</th><th>Ended</th><th>Data</th></tr></thead><tbody>`;
  if(!C.length)h+='<tr><td colspan="13" class="muted" style="text-align:center">No charges in this range</td></tr>';
  h+=grouped('charges',[...C].reverse(),c=>c.d.wall_start,chargeSum,13,c=>{const x=c.d.data,id=c.d.id,open=OPEN.has(id);
    return `<tr class="row${open?' open':''}" data-id="${id}"><td>${c.log?dt(c.d.wall_start).toLocaleDateString(undefined,{year:'numeric',month:'short',day:'numeric'}):tstr(c.d.wall_start)}</td><td>${c.type}</td><td>${c.place}</td><td>${hm(x.charge_s||c.d.duration_s)}</td><td><b>${fmt(c.kwh,1)}</b></td>
    <td>${c.wall!=null?fmt(c.wall,1):'\u2014'}</td><td>${c.loss!=null?fmt(c.loss*100,0)+'%':'\u2014'}</td><td>${fmt(x.soc_start,0)} \u2192 ${fmt(x.soc_end,0)}%${x.soc_target>0?' <span class="muted">/ '+fmt(x.soc_target,0)+'</span>':''}</td>
    <td>${fmt(x.avg_kw,1)}</td><td>${fmt(x.peak_kw,1)}</td><td>${c.cost!=null?'$'+fmt(c.cost,2)+(c.costGuess?'<span class="muted">?</span>':''):'\u2014'}</td>
    <td class="muted">${c.d.end_reason||''}</td><td>${flagCell(c.d)}</td></tr>
    <tr class="detail" data-for="${id}"${open?'':' hidden'}><td colspan="13">${c.log?'':curveHtml(c)}<div class="dgrid">${chargeDetail(c)}</div></td></tr>`});
  h+='</tbody></table></div></div>';
  if(K.length){   // plugged in, not charging: keeping the pack warm, departure-time warming of the battery and cabin
    h+=`<div class="card" style="margin-top:16px"><h2>Plugged-in conditioning</h2><div class="sub">Newest first. Times the truck was plugged in and drew power from the station without charging: keeping a cold battery warm, or warming the battery and cabin for a departure time. Not counted in the charges above.</div><div class="scroll"><table><thead><tr>
      <th>Start</th><th>Duration</th><th>From station</th><th>Coolant heater</th><th>Battery heating</th><th>Pack temperature</th><th>Outside</th><th>Battery</th><th>Cost</th><th>Ended</th><th>Data</th></tr></thead><tbody>`;
    h+=grouped('cond',[...K].reverse(),c=>c.d.wall_start,condSum,11,c=>{const x=c.d.data,id=c.d.id,open=OPEN.has(id);
      return `<tr class="row${open?' open':''}" data-id="${id}"><td>${tstr(c.d.wall_start)}</td><td>${hm(c.d.duration_s)}</td><td><b>${c.wall!=null?fmt(c.wall,2)+' kWh':'\u2014'}</b></td><td>${heaterCell(x,null)}</td><td>${num(x.heat_s)!=null?hm(x.heat_s):'\u2014'}</td>
      <td>${tempPair(x.t_pack_start_c,x.t_pack_end_c)}</td><td>${tempPair(x.t_ext_start_c,x.t_ext_end_c)}</td><td>${fmt(x.soc_start,0)} \u2192 ${fmt(x.soc_end,0)}%</td>
      <td>${c.wall!=null&&c.cost!=null?'$'+fmt(c.cost,2):'\u2014'}</td><td class="muted">${c.d.end_reason||''}</td><td>${flagCell(c.d)}</td></tr>
      <tr class="detail" data-for="${id}"${open?'':' hidden'}><td colspan="11">${curveHtml(c)}</td></tr>`});
    h+='</tbody></table></div></div>'}
  app.innerHTML=h;
  const rowShown=x=>!(x.classList.contains('detail')&&!OPEN.has(x.dataset.for))&&(!x.dataset.mg||app.querySelector(`tr.mrow[data-m="${x.dataset.mg}"]`).classList.contains('open'));
  app.querySelectorAll('tr.mrow').forEach(r=>r.onclick=()=>{const key=r.dataset.m,open=!r.classList.contains('open');MSTATE[key]=open;localStorage.setItem('months',JSON.stringify(MSTATE));
    r.classList.toggle('open',open);
    if(r.classList.contains('yrow'))app.querySelectorAll(`tr[data-yg="${key}"]`).forEach(x=>{x.hidden=!open||(!x.classList.contains('mrow')&&!rowShown(x))});   // a year: its months, and the rows of the open ones
    else app.querySelectorAll(`tr[data-mg="${key}"]`).forEach(x=>{x.hidden=!open||!rowShown(x)});
    if(open)drawCurves(r.parentNode)});
  app.querySelectorAll('tr.row').forEach(r=>r.onclick=()=>{const id=r.dataset.id,d=app.querySelector(`tr.detail[data-for="${id}"]`);
    if(OPEN.has(id)){OPEN.delete(id);d.hidden=true;r.classList.remove('open')}else{OPEN.add(id);d.hidden=false;r.classList.add('open');drawCurves(d.parentNode)}});
  barChart($('#bars'),T.slice(-60),avg);scatter($('#scat'),T);drawCurves(app)}
{const r=HASH.find(h=>h.startsWith('rates='));if(r){const v=r.slice(6).split('/');['rateHome','rateWork','rateAway'].forEach((k,i)=>{if(v[i])localStorage.setItem(k,v[i])})}}
function buildRates(){   // Home (or Home 1, Home 2 ...), Work, Away; rebuilt only when the number of homes changes
  const box=$('#rates'),want=String(HOMES);if(box.dataset.n===want)return;box.dataset.n=want;
  const items=[];for(let n=1;n<=HOMES;n++)items.push([homeKey(n),homeName(n),'Electricity price at '+homeName(n).toLowerCase()+', per kWh'+(n>1?' (empty: the same as home 1)':''),'0.13']);
  items.push(['rateWork','Work','Price at work, per kWh (0 if it is free)','0.00'],['rateAway','Away','Price anywhere else (public chargers), per kWh','0.48']);
  box.innerHTML=items.map(([k,l,t,ph])=>`<label class="rate" title="${t}">${l} $<input id="${k}" type="number" step="0.01" min="0" placeholder="${ph}"></label>`).join('');
  for(const [k] of items){const el=document.getElementById(k);el.value=localStorage.getItem(k)||'';el.oninput=()=>{if(el.value==='')localStorage.removeItem(k);else localStorage.setItem(k,el.value);render()}}}
buildRates();
async function refresh(){try{const r=await fetch('api/records',{cache:'no-store'});ALL=await r.json();$('#unsample').hidden=!ALL.some(d=>d.sample);$('#asof').textContent=`${ALL.length} records \u00b7 updated ${new Date().toLocaleTimeString(undefined,{hour:'numeric',minute:'2-digit'})}`;render()}
  catch(e){$('#asof').textContent='could not load the data: '+e}}
$('#unsample').onclick=async()=>{if(!confirm('Delete the sample long trip? Only its made-up records go; your own are not touched.'))return;
  await fetch('api/sample',{method:'POST',headers:{'Content-Type':'application/json','X-Dashboard':'1'},body:JSON.stringify({action:'remove'})});refresh()};
{const r=localStorage.getItem('range');if(r!=null&&[...$('#range').options].some(o=>o.value===r))$('#range').value=r}
$('#range').onchange=()=>{localStorage.setItem('range',$('#range').value);render()};addEventListener('resize',()=>{clearTimeout(window._rt);window._rt=setTimeout(render,150)});
refresh();setInterval(refresh,60000);
</script></body></html>
"""


OSM_TILES = "https://tile.openstreetmap.org/{z}/{x}/{y}.png"


def tile_url(choice):
    """--map: "osm", or a tile URL with {z}, {x} and {y} (https only). None = no map background."""
    if not choice:
        return None
    if choice.lower() == "osm":
        return OSM_TILES
    if choice.startswith("https://") and all(k in choice for k in ("{z}", "{x}", "{y}")):
        return choice
    raise ValueError("--map takes osm or an https tile URL with {z}, {x} and {y}")


def journeys_page(tiles=None):
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "journeys.html"), encoding="utf-8") as f:
        page = f.read()
    page = page.replace("/*TILES*/null", json.dumps(tiles).replace("<", "\\u003c") if tiles else "null")
    return page.replace("/*STYLE*/", PAGE[PAGE.index("<style>"):PAGE.index("</style>") + len("</style>")])


def make_handler(data_dir, places=None, tiles=None):
    places = places or journeys.Places()

    def all_journeys():
        return journeys.build(load(data_dir), journeys.load_overrides(data_dir), places)

    class Handler(BaseHTTPRequestHandler):
        server_version = "aa-bridge-dashboard/1"

        def log_message(self, fmt, *args):
            pass

        def _send(self, code, ctype, body):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path in ("/", "/index.html"):
                self._send(200, "text/html; charset=utf-8", PAGE.encode())
            elif path == "/api/records":
                self._send(200, "application/json", json.dumps(load(data_dir)).encode())
            elif path in ("/journeys", "/journeys.html"):
                self._send(200, "text/html; charset=utf-8", journeys_page(tiles).encode())
            elif path == "/api/journeys":
                self._send(200, "application/json", json.dumps([journeys.summary(j) for j in all_journeys()]).encode())
            elif path == "/api/journey":
                want = (parse_qs(self.path.split("?", 1)[1]) if "?" in self.path else {}).get("id", [""])[0]
                j = next((j for j in all_journeys() if j["id"] == want), None)
                if j:
                    self._send(200, "application/json", json.dumps(j).encode())
                else:
                    self._send(404, "text/plain", b"no such long trip\n")
            else:
                self._send(404, "text/plain", b"not found\n")

        def do_POST(self):
            # Adds or removes the sample long trip (<data>/sample/ only). A custom header is required: a page on another site cannot send one without the
            # browser asking this server first (which it does not answer), so only this dashboard's own pages can do this.
            if self.path.split("?", 1)[0] != "/api/sample" or self.headers.get("X-Dashboard") != "1":
                self._send(403, "text/plain", b"refused\n")
                return
            try:
                body = json.loads(self.rfile.read(min(int(self.headers.get("Content-Length") or 0), 1000)) or b"{}")
            except ValueError:
                body = {}
            action = body.get("action") if isinstance(body, dict) else None
            if action == "add":
                journeys.add_sample(data_dir, time.time())
                self._send(200, "application/json", b'{"ok": true}')
            elif action == "remove":
                self._send(200, "application/json", json.dumps({"ok": True, "removed": journeys.remove_sample(data_dir)}).encode())
            else:
                self._send(400, "text/plain", b"action: add or remove\n")

    return Handler


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--data", default="./telemetry-data", help="the receiver's --data directory")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8098)
    ap.add_argument("--places", help="a GeoNames city list (cities15000.txt), to name the towns of long trips; looked up locally")
    ap.add_argument("--map", help="osm: draw long trips' routes over OpenStreetMap (the browser downloads the map pictures, so the map server sees the area "
                                  "shown); or an https tile URL with {z}/{x}/{y}. Default: no map background, nothing downloaded")
    a = ap.parse_args()
    try:
        tiles = tile_url(a.map)
    except ValueError as e:
        sys.exit(str(e))
    if not os.path.isdir(a.data):
        sys.exit("no such directory: %s" % a.data)
    srv = ThreadingHTTPServer((a.host, a.port), make_handler(a.data, journeys.Places(a.places) if a.places else None, tiles))
    print("dashboard on http://%s:%d/ (reading %s)" % (a.host, a.port, os.path.abspath(a.data)), file=sys.stderr)
    srv.serve_forever()


if __name__ == "__main__":
    main()
