const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const html = fs.readFileSync(path.join(__dirname, '../../components/dormhub_web/web/index.html'), 'utf8');
const script = html.match(/<script>([\s\S]*?)<\/script>/)[1];

function harness() {
  const elements = new Map();
  for (const match of html.matchAll(/\bid="([^"]+)"/g)) {
    const id = match[1];
    elements.set(id, {
      id, value: '', checked: false, disabled: false, innerHTML: '', textContent: '', style: {},
      contains(node) { return node?.formId === id; },
      reset() {}, scrollIntoView() {}, addEventListener() {}, setAttribute() {},
    });
  }
  const days = [1, 2, 3, 4, 5, 6, 0].map(day => ({value: String(day), checked: false}));
  const requests = [];
  const context = vm.createContext({
    window: {DORMHUB_TEST: true}, TextEncoder, Date, URL, Blob,
    document: {
      activeElement: null, getElementById: id => elements.get(id),
      querySelectorAll: selector => selector === '#weekdayPicks input' ? days :
        selector === '#weekdayPicks input:checked' ? days.filter(day => day.checked) : [],
      addEventListener() {},
    },
    setTimeout: () => 0, clearTimeout() {}, confirm: () => true,
    fetch: async (url, options) => { requests.push({url, options}); return {ok: true, json: async () => ({})}; },
  });
  vm.runInContext(script, context);
  return {
    context, elements, days, requests,
    run: source => vm.runInContext(source, context),
    value: (id, value) => { elements.get(id).value = String(value); },
    setState: value => { context.fixture = value; vm.runInContext('state=fixture', context); },
    captureManage() {
      context.calls = [];
      vm.runInContext('manage=async(collection,operation,extra={})=>calls.push({collection,operation,...extra})', context);
    },
  };
}

function plain(value) { return JSON.parse(JSON.stringify(value)); }
const csv = '课程,星期,开始,结束\n数学,周一,08:30,10:00\n英语,周二,10:10,11:40';
function fixture() {
  return {
    courses: [{id: 41, name: '数学', room: '203', teacher: '王老师', weekday: 1, start_minute: 510,
      end_minute: 600, week_mask: 262143, parity: 0, remind_minutes: 20, enabled: true}],
    tasks: [{id: 72, title: '函数练习', description: '第 4 页', course: '数学', due: 1791160200,
      reminder: 0, type: 1, status: 0, priority: 2, repeat: 0}],
    alarms: [], course_exceptions: [], calendar_rules: [],
    semester: {start: 1788105600, end: 1798646399, weeks: 18},
    settings: {device_name: '测试设备', volume: 60, quiet_start: 1380, quiet_end: 420,
      wifi_ssid: '', wifi_password: '', web_password: 'test-hotspot-only', muted: false, do_not_disturb: false},
    focus: {status: 0, subject: '自主学习', work_minutes: 25, break_minutes: 5,
      remaining_seconds: 1500, task_id: 0, awaiting_completion: false, history: [], subject_history: []},
  };
}

test('Excel TSV, CSV quotes and source line numbers survive parsing', () => {
  const h = harness();
  h.context.table = '\uFEFF课程\t星期\t开始\t结束\t教师\r\n"语文,阅读"\t星期一\t08:00\t09:00\t"张\n老师"\r\n英语\t周二\t10:00\t11:00\t李老师\r\n';
  const result = plain(h.run('parseCourseImport(table)'));
  assert.deepEqual(result.errors, []);
  assert.deepEqual(result.lines, [2, 4]);
  assert.equal(result.records[0].name, '语文,阅读');
  assert.equal(result.records[0].teacher, '张\n老师');
  assert.equal(result.records[0].weekday, 1);
  h.context.table = '课程,星期,开始,结束,教师\n"英语 ""阅读""",0,510,600,"李,老师"';
  const quoted = plain(h.run('parseCourseImport(table)'));
  assert.equal(quoted.records[0].name, '英语 "阅读"');
  assert.equal(quoted.records[0].teacher, '李,老师');
});

test('row errors block imports and respect firmware UTF-8 capacities', () => {
  const h = harness();
  h.context.table = `课程,星期,开始,结束\n${'数'.repeat(16)},1,08:00,09:00\n英语,7,08:00,09:00\n语文,2,10:00,09:00\n物理,3,25:00,26:00\n缺列,4,08:00`;
  const result = plain(h.run('parseCourseImport(table)'));
  assert.equal(result.records.length, 0);
  assert.equal(result.errors.length, 5);
  assert.match(result.errors[0], /第 2 行.*UTF-8/);
  assert.match(result.errors[1], /第 3 行.*星期/);
  assert.match(result.errors[2], /第 4 行.*结束时间/);
  assert.match(result.errors[3], /第 5 行.*时间/);
  assert.match(result.errors[4], /第 6 行.*实际 3 列/);
  assert.match(h.run('parseCourseImport("课程,课程名称,星期,开始,结束\\nA,A,1,08:00,09:00").errors[0]'), /重复/);
  assert.match(h.run('parseCourseImport("课程,开始,结束\\nA,08:00,09:00").errors[0]'), /缺少表头.*星期/);
  assert.match(h.run('parseCourseImport("课程,星期,开始,结束\\n\\\"未闭合,1,08:00,09:00").errors[0]'), /引号未闭合/);
});

test('week 32 keeps unsigned bits and discontiguous weeks round trip', () => {
  const h = harness();
  assert.equal(h.run('parseWeeks("1-32")'), 4294967295);
  assert.equal(h.run('parseWeeks("32")'), 2147483648);
  assert.equal(h.run('maskToWeeks(parseWeeks("1-8,10,12-18,32"))'), '1-8,10,12-18,32');
  assert.throws(() => h.run('parseWeeks("18-1")'), /结束周/);
  assert.throws(() => h.run('parseWeeks("33")'), /1–32/);
});

test('append and replace capacities use the actual existing course count', () => {
  const h = harness(); h.context.table = csv;
  assert.match(h.run('parseCourseImport(table,95,false).errors[0]'), /97 节/);
  assert.deepEqual(plain(h.run('parseCourseImport(table,95,true).errors')), []);
});

test('preview is required, invalid or changed source cannot submit, and batch touches courses only', async () => {
  const h = harness(); h.setState(fixture()); h.captureManage(); h.value('coursePaste', csv); h.value('importMode', 'append');
  await h.run('applyCourseImport()'); assert.equal(h.context.calls.length, 0);
  h.run('previewCourses()'); assert.equal(h.elements.get('applyCourses').disabled, false);
  h.value('coursePaste', csv + '\n语文,周三,10:00,11:00');
  await h.run('applyCourseImport()'); assert.equal(h.context.calls.length, 0);
  h.run('previewCourses()'); await h.run('applyCourseImport()');
  assert.equal(h.context.calls.length, 1);
  const call = plain(h.context.calls[0]);
  assert.equal(call.collection, 'courses'); assert.equal(call.operation, 'batch'); assert.equal(call.replace, false);
  assert.equal(call.records.length, 3); assert.equal('tasks' in call, false); assert.equal('focus' in call, false);
  assert.equal(h.elements.get('applyCourses').disabled, true);
  h.value('coursePaste', '课程,星期,开始,结束\n错误,7,08:00,09:00');
  h.run('previewCourses()'); await h.run('applyCourseImport()'); assert.equal(h.context.calls.length, 1);
  assert.equal(h.elements.get('applyCourses').disabled, true);
});

test('task completion uses stable IDs and expected due, including repeat undo', async () => {
  const h = harness(); h.setState(fixture()); h.captureManage();
  await h.run('toggleTask(72,true,1791160200)'); await h.run('toggleTask(72,false,1791246600)');
  assert.deepEqual(plain(h.context.calls), [
    {collection: 'tasks', operation: 'complete', id: 72, record: {expected_due: 1791160200}},
    {collection: 'tasks', operation: 'reopen', id: 72, record: {expected_due: 1791246600}},
  ]);
  assert.match(h.run('taskActions({...state.tasks[0],repeat:1,can_undo_repeat:true})'), /撤销本次完成/);
});

test('starting homework brings subject and ID; resolving completion sends snapshot guards', async () => {
  const h = harness(); const data = fixture(); h.setState(data); h.captureManage();
  h.value('fw', 25); h.value('fb', 5); await h.run('startTaskFocus(72)');
  assert.deepEqual(plain(h.context.calls[0]), {collection: 'focus', operation: 'start', record:
    {task_id: 72, subject: '数学', work_minutes: 25, break_minutes: 5}});
  data.focus.awaiting_completion = true; data.focus.pending_task_id = 72; data.focus.pending_task_due = 1791160200; h.setState(data);
  assert.match(h.run('completionHtml()'), /resolveFocus\(true,72,1791160200\)/);
  await h.run('resolveFocus(false,72,1791160200)');
  assert.deepEqual(plain(h.context.calls[1]), {collection: 'focus', operation: 'resolve', record:
    {completed: false, task_id: 72, expected_due: 1791160200}});
});

test('homework without a course uses the model default instead of a truncated long title', async () => {
  const h=harness(),data=fixture();data.tasks[0].course='';data.tasks[0].title='很长的作业标题'.repeat(3);
  h.setState(data);h.captureManage();h.value('fw',25);h.value('fb',5);
  await h.run('startTaskFocus(72)');
  assert.equal(h.context.calls[0].record.subject,'自主学习');assert.equal(h.elements.get('fs').readOnly,true);
  h.value('focusTask',0);h.run('chooseFocusTask()');assert.equal(h.elements.get('fs').readOnly,false);
});

test('poll updates leave dirty and actively focused form inputs untouched', () => {
  const h = harness(); h.setState(fixture());
  h.run('syncForms()'); assert.equal(h.elements.get('sdn').value, '测试设备');
  h.value('sdn', '正在编辑'); h.value('fs', '新的科目'); h.value('json', '{"draft":true}');
  h.run('markDirty("settingsForm");markDirty("focusForm");markDirty("json");syncForms()');
  assert.equal(h.elements.get('sdn').value, '正在编辑'); assert.equal(h.elements.get('fs').value, '新的科目');
  assert.equal(h.elements.get('json').value, '{"draft":true}');
  h.run('dirtyForms.clear()'); h.context.document.activeElement = {formId: 'settingsForm'}; h.run('syncForms()');
  assert.equal(h.elements.get('sdn').value, '正在编辑');
});

test('custom weekdays use Sunday bit 0 and presets have correct masks', () => {
  const h = harness(); h.value('alarmRepeat', 'workdays'); h.run('updateAlarmRepeat()');
  assert.equal(h.run('alarmWeekMask()'), 62);
  h.value('alarmRepeat', 'weekend'); h.run('updateAlarmRepeat()'); assert.equal(h.run('alarmWeekMask()'), 65);
  h.value('alarmRepeat', 'custom'); h.days.forEach(day => day.checked = ['0', '3'].includes(day.value));
  assert.equal(h.run('alarmWeekMask()'), 9);
  h.value('alarmRepeat', 'once'); h.run('updateAlarmRepeat()'); assert.equal(h.run('alarmWeekMask()'), 0);
  assert.equal(h.elements.get('alarmDate').required, true);
});

test('date conversions and task filtering use Beijing midnight', () => {
  const h = harness();
  assert.equal(h.run('dateEpoch("2026-10-05","00:00")'), Date.parse('2026-10-04T16:00:00Z') / 1000);
  assert.equal(h.run('inputDateTime(dateEpoch("2026-10-05","23:59"))'), '2026-10-05T23:59');
  assert.throws(() => h.run('dateEpoch("2026-02-30")'), /日期无效/);
  h.context.tasks = [{due: Date.parse('2026-10-04T16:00:00Z') / 1000}, {due: Date.parse('2026-10-05T16:00:00Z') / 1000}];
  assert.equal(h.run('filterTasks(tasks,"today","2026-10-05").length'), 1);
  assert.equal(h.run('filterTasks(tasks,"tomorrow","2026-10-05").length'), 1);
  assert.equal(h.run('dayKeyText(2026277)'), '2026-10-05');
  assert.equal(h.run('dayKeyText(2024059)'), '2024-02-29');
});

test('network requests have no page login or password authentication header', async () => {
  const h = harness(); await h.run('api("/api/state")');
  assert.deepEqual(plain(h.requests[0].options), {cache: 'no-store'});
  assert.doesNotMatch(html, /sessionStorage|X-DormHub-Password|function login|prompt\(/);
  assert.doesNotMatch(html, /https:\/\/[^"']+\.(?:js|css)/);
});

test('course and task edits submit stable IDs without a full state import', async () => {
  const h = harness(); h.setState(fixture()); h.captureManage();
  for (const [id,value] of Object.entries({courseId:41,cn:'数学编辑',cr:'203',ct:'王老师',cw:1,
    cs:'08:30',ce:'10:00',cweeks:'1-8,10,32',cp:0,crm:20})) h.value(id,value);
  h.elements.get('cen').checked=true;
  await h.run('saveCourse({preventDefault(){}})');
  assert.equal(h.context.calls[0].collection,'courses');assert.equal(h.context.calls[0].id,41);
  assert.equal(h.context.calls[0].record.week_mask,h.run('parseWeeks("1-8,10,32")'));
  for (const [id,value] of Object.entries({taskId:72,tt:'练习编辑',tx:'',tc:'数学',td:'2026-10-05T20:00',
    tr:'',ty:1,tp:3,trepeat:2})) h.value(id,value);
  await h.run('saveTask({preventDefault(){}})');
  const taskCall=plain(h.context.calls[1]);
  assert.equal(taskCall.collection,'tasks');assert.equal(taskCall.operation,'update');assert.equal(taskCall.id,72);
  assert.equal(taskCall.record.repeat,2);assert.equal(taskCall.record.due,Date.parse('2026-10-05T20:00:00+08:00')/1000);
});

test('once-only alarm date and time are saved together and empty weekday selection is rejected', async () => {
  const h=harness();h.setState(fixture());h.captureManage();
  for(const [id,value] of Object.entries({alarmId:'',an:'测试一次性',at:'06:45',as:5,ay:0,
    alarmRepeat:'once',alarmDate:'2099-01-01'}))h.value(id,value);
  h.elements.get('aenabled').checked=true;h.elements.get('ag').checked=true;
  await h.run('saveAlarm({preventDefault(){}})');
  assert.equal(h.context.calls.length,1);
  assert.equal(h.context.calls[0].record.one_shot,Date.parse('2099-01-01T06:45:00+08:00')/1000);
  assert.equal(h.context.calls[0].record.weekdays,0);
  h.value('alarmRepeat','custom');h.days.forEach(day=>day.checked=false);
  await h.run('saveAlarm({preventDefault(){}})');
  assert.equal(h.context.calls.length,1);assert.match(h.elements.get('alarmStatus').textContent,/至少选择一个星期/);
});

test('two-day swaps preserve actual/source dates and reject ranges or identical dates', async () => {
  const h=harness();h.setState(fixture());h.captureManage();
  for(const [id,value] of Object.entries({calendarType:1,calendarStart:'2026-10-10',calendarEnd:'2026-10-10',
    calendarSourceDate:'2026-10-05'}))h.value(id,value);
  await h.run('saveCalendar({preventDefault(){}})');
  assert.equal(h.context.calls.length,1);assert.equal(h.context.calls[0].record.source_date,Date.parse('2026-10-05T00:00:00+08:00')/1000);
  h.value('calendarEnd','2026-10-11');await h.run('saveCalendar({preventDefault(){}})');
  assert.equal(h.context.calls.length,1);assert.match(h.elements.get('calendarStatus').textContent,/同一天/);
  h.value('calendarEnd','2026-10-10');h.value('calendarSourceDate','2026-10-10');
  await h.run('saveCalendar({preventDefault(){}})');assert.equal(h.context.calls.length,1);
});

test('state conflicts refresh the device state and release the save guard', async () => {
  const h=harness();h.setState(fixture());h.context.refreshCalls=[];
  h.run('refresh=async()=>refreshCalls.push(1)');
  h.context.fetch=async()=>({ok:false,status:409,text:async()=>'任务已变化，请刷新'});
  await assert.rejects(h.run('manage("tasks","complete",{id:72,record:{expected_due:123}})'),/任务已变化/);
  assert.equal(h.context.refreshCalls.length,1);assert.equal(h.run('mutationPending'),false);
});

test('audio transport formats time and maps player state onto the controls', async () => {
  const h = harness();
  assert.equal(h.run('formatClock(0)'), '0:00');
  assert.equal(h.run('formatClock(59)'), '0:59');
  assert.equal(h.run('formatClock(605)'), '10:05');
  h.run('audioStatus={state:"playing",file:"song.mp3",elapsed:65,total:200,volume:40}');
  h.run('audioFiles=[{name:"song.mp3"},{name:"other.wav"}]');
  h.run('renderAudioStatus()');
  assert.equal(h.elements.get('npTitle').textContent, 'song.mp3');
  assert.equal(h.elements.get('npElapsed').textContent, '1:05');
  assert.equal(h.elements.get('npTotal').textContent, '3:20');
  assert.equal(h.elements.get('npToggle').textContent, '暂停');
  assert.equal(h.elements.get('npToggle').disabled, false);
  assert.equal(h.elements.get('npSeek').disabled, false);
  assert.equal(h.elements.get('npSeek').value, 33);
});

test('idle and paused audio report distinctly and disable seek without a length', () => {
  const h = harness();
  h.run('audioStatus={state:"paused",file:"w.wav",elapsed:10,total:0,volume:0}');
  h.run('renderAudioStatus()');
  assert.match(h.elements.get('npTitle').textContent, /已暂停/);
  assert.equal(h.elements.get('npToggle').textContent, '继续');
  // An unknown length must not offer a seek bar that cannot be positioned.
  assert.equal(h.elements.get('npSeek').disabled, true);
  assert.equal(h.elements.get('npTotal').textContent, '--:--');
  h.run('audioStatus={state:"idle",file:"",elapsed:0,total:0,volume:30}');
  h.run('renderAudioStatus()');
  assert.equal(h.elements.get('npTitle').textContent, '未在播放');
  assert.equal(h.elements.get('npToggle').disabled, true);
});

test('audio playback requests carry the file name and pool player actions', async () => {
  const h = harness();
  h.run('audioFiles=[{name:"a.mp3"},{name:"b.wav"}]');
  await h.run('playAt(1)');
  const call = plain(h.requests.at(-1));
  assert.match(call.url, /\/api\/action/);
  assert.deepEqual(JSON.parse(call.options.body), {action: 'audio_play', file: 'b.wav'});
  // Toggling while playing must pause, never restart the track.
  h.run('audioStatus={state:"playing",file:"b.wav",elapsed:5,total:60,volume:50}');
  await h.run('toggleAudio()');
  assert.equal(JSON.parse(plain(h.requests.at(-1)).options.body).action, 'audio_pause');
  h.run('audioStatus={state:"paused",file:"b.wav",elapsed:5,total:60,volume:50}');
  await h.run('toggleAudio()');
  assert.equal(JSON.parse(plain(h.requests.at(-1)).options.body).action, 'audio_resume');
});

test('relative track movement respects loop and shuffle settings', async () => {
  const h = harness();
  h.run('audioFiles=["a.mp3","b.wav","c.mp3"].map(n=>({name:n}))');
  h.run('audioTrackIndex=2');
  // Past the end without loop, nothing new is requested.
  h.elements.get('npLoop').checked = false;
  h.elements.get('npShuffle').checked = false;
  h.requests.length = 0;
  await h.run('playRelative(1)');
  assert.equal(h.requests.length, 0);
  h.elements.get('npLoop').checked = true;
  await h.run('playRelative(1)');
  assert.equal(JSON.parse(plain(h.requests.at(-1)).options.body).file, 'a.mp3');
  await h.run('playRelative(-1)');
  assert.equal(JSON.parse(plain(h.requests.at(-1)).options.body).file, 'c.mp3');
});
