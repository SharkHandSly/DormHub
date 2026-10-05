// Local UI preview with explicitly labelled test fixtures; no device writes.
// node tests/web/preview-server.cjs [port]
const http = require('node:http');
const fs = require('node:fs');
const path = require('node:path');
const port = Number(process.argv[2] || 8765);
const previewHtml = () => fs.readFileSync(path.join(__dirname, '../../components/dormhub_web/web/index.html'), 'utf8')
  .replace('<header><b>DormHub</b>', '<header><b>DormHub · 测试预览</b>');
const epoch = (date, time = '00:00') => Date.parse(`${date}T${time}:00+08:00`) / 1000;
const key = (now = Date.now() / 1000) => new Date(now * 1000 + 8 * 3600000).toISOString().slice(0, 10);
const today = key(), tomorrow = key(epoch(today) + 86400);
const dayKey = date => Number(date.slice(0,4))*1000 + Math.floor((epoch(date)-epoch(`${date.slice(0,4)}-01-01`))/86400);
const course = {id: 41, name: '测试课程：数学', room: '测试教室 203', teacher: '测试教师', weekday: 1,
  start_minute: 510, end_minute: 600, week_mask: 262143, parity: 0, remind_minutes: 20, enabled: true};
const data = {
  schema: 3, semester: {start: epoch('2026-08-31'), end: epoch('2027-01-17', '23:59'), weeks: 20},
  courses: [course, {...course, id: 42, name: '测试课程：英语', weekday: 2, start_minute: 610, end_minute: 700}],
  tasks: [{id: 72, title: '测试作业：函数练习', description: '仅用于检查交互与排版', course: '数学',
    due: epoch(today, '20:00'), reminder: epoch(today, '19:00'), type: 1, status: 0, priority: 3, repeat: 0},
    {id: 73, title: '测试任务：整理学习资料', description: '', course: '', due: epoch(tomorrow, '18:00'),
      reminder: 0, type: 0, status: 0, priority: 1, repeat: 1}],
  alarms: [{id: 61, title: '测试闹钟：起床', one_shot: 0, minute: 420, weekdays: 62, snooze: 5,
    type: 0, enabled: true, gradual: true}], course_exceptions: [], calendar_rules: [],
  focus: {subject: '自主学习', work_minutes: 25, break_minutes: 5, today_seconds: 1500, cycles: 1,
    remaining_seconds: 1500, status: 0, task_id: 0, awaiting_completion: false, pending_task_id: 0,
    pending_task_due: 0, history: [{day: dayKey(today), seconds: 1500, cycles: 1}],
    subject_history: [{subject: '数学', seconds: 1500, days: [{day: dayKey(today), seconds: 1500}]}]},
  settings: {device_name: '测试预览设备', volume: 60, quiet_start: 1380, quiet_end: 420, muted: false,
    do_not_disturb: false, wifi_ssid: '', wifi_password: '', web_password: 'test-hotspot-password'},
};
function send(response, status, body, type = 'application/json; charset=utf-8') {
  response.writeHead(status, {'Content-Type': type, 'Cache-Control': 'no-store'});
  response.end(typeof body === 'string' ? body : JSON.stringify(body));
}
let audioStatus = {state: 'idle', file: '', elapsed: 0, total: 0, volume: 60, supported: true};
const audioTracks = {'测试音频：晨间曲.mp3': 214, '测试音频：提示音.wav': 6};
const server = http.createServer(async (request, response) => {
  const url = new URL(request.url, `http://127.0.0.1:${port}`);
  if (url.pathname === '/') return send(response, 200, previewHtml(), 'text/html; charset=utf-8');
  if (url.pathname === '/api/state') return send(response, 200, data);
  if (url.pathname === '/api/timetable') {
    const date = url.searchParams.get('date') || today;
    const occurrence = (item, day) => ({...item, start: epoch(day, `${String(Math.floor(item.start_minute/60)).padStart(2,'0')}:${String(item.start_minute%60).padStart(2,'0')}`),
      end: epoch(day, `${String(Math.floor(item.end_minute/60)).padStart(2,'0')}:${String(item.end_minute%60).padStart(2,'0')}`), current: false, changed: false});
    return send(response, 200, {date, week: 6, courses: data.courses.map(item => occurrence(item, date)),
      current: null, tomorrow: data.courses.map(item => occurrence(item, key(epoch(date) + 86400)))});
  }
  if (url.pathname === '/api/audio') return send(response, 200, [
    {name: '测试音频：晨间曲.mp3', size: 3145728, format: 'MP3'},
    {name: '测试音频：提示音.wav', size: 262144, format: 'WAV'}]);
  // Mirrors the firmware status shape so the page's player can be exercised
  // without a device; playback state is simulated from the action calls below.
  if (url.pathname === '/api/audio/status') return send(response, 200, audioStatus);
  if (url.pathname === '/api/daily') return send(response, 200, {quote: '测试预览内容', quote_source: '测试数据',
    poem_title: '测试预览', poem: '此处用于检查每日内容排版。', poem_author: '测试数据', english: 'Preview content.', english_author: 'Test fixture', translation: '预览内容。'});
  if (url.pathname === '/api/manage' && request.method === 'POST') {
    let body = ''; for await (const part of request) body += part;
    try {
      const change = JSON.parse(body), {collection, operation, record = {}} = change;
      if (collection === 'focus') {
        if (operation === 'start') Object.assign(data.focus, record, {status: 1, remaining_seconds: record.work_minutes*60});
        if (operation === 'resolve') {
          if (record.completed) { const task=data.tasks.find(item=>item.id===record.task_id);if(task)task.status=1; }
          Object.assign(data.focus, {awaiting_completion: false, pending_task_id: 0, pending_task_due: 0});
        }
      } else if (['settings', 'semester'].includes(collection)) Object.assign(data[collection], record);
      else if (Array.isArray(data[collection])) {
        const items = data[collection], index = collection === 'course_exceptions' ? change.index : items.findIndex(item => item.id === change.id);
        if (operation === 'batch') data[collection] = [...(change.replace ? [] : items), ...change.records.map((item, n) => ({...item, id: 90+n}))];
        if (operation === 'add') items.push({...record, id: Math.max(0,...items.map(item=>item.id||0))+1});
        if (operation === 'update' && index >= 0) Object.assign(items[index], record);
        if (operation === 'delete' && index >= 0) items.splice(index, 1);
        if (operation === 'complete' && index >= 0) items[index].status=1;
        if (operation === 'reopen' && index >= 0) items[index].status=0;
      }
      return send(response, 200, {ok: true});
    } catch (error) { return send(response, 400, error.message, 'text/plain; charset=utf-8'); }
  }
  if (url.pathname === '/api/action' && request.method === 'POST') {
    let body = ''; for await (const part of request) body += part;
    const action = JSON.parse(body).action;
    const file = JSON.parse(body).file;
    if (action === 'audio_play' && audioTracks[file]) {
      audioStatus = {state: 'playing', file, elapsed: 0, total: audioTracks[file], volume: 60, supported: true};
    }
    if (action === 'audio_pause' && audioStatus.state === 'playing') audioStatus.state = 'paused';
    if (action === 'audio_resume' && audioStatus.state === 'paused') audioStatus.state = 'playing';
    if (action === 'audio_stop') audioStatus = {...audioStatus, state: 'idle', file: '', elapsed: 0, total: 0};
    if (action === 'audio_seek' && audioStatus.state !== 'idle') {
      audioStatus.elapsed = Math.min(audioStatus.total, Number(JSON.parse(body).seconds) || 0);
    }
    if (action === 'focus_stop') {
      data.focus.status=0;
      if (data.focus.task_id) Object.assign(data.focus,{awaiting_completion:true,pending_task_id:data.focus.task_id,
        pending_task_due:data.tasks.find(item=>item.id===data.focus.task_id)?.due||0});
    }
    if (action === 'focus_toggle') data.focus.status=data.focus.status===1?2:1;
    return send(response, 200, {accepted: true});
  }
  send(response, 404, {error: 'Not found'});
});
server.listen(port, '127.0.0.1', () => process.stdout.write(`DormHub test preview: http://127.0.0.1:${port}\n`));
