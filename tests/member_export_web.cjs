/**
 * @file member_export_web.cjs
 * @brief Автономная проверка форматов и защит экспортёра на имитации DOM.
 * @date 29.11.2026
 * Не требует Telegram, сети или доступа к данным авторизации.
 */
'use strict';
const assert = require('node:assert/strict');
const { readFileSync } = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const source = readFileSync(path.join(__dirname, '../tools/export_members_web.js'), 'utf8');

function fixture() {
    const state = {
        peerId: '-1234567890',
        time: 1795968000000,
        rows: [['10', 'Тест "Имя"', 'владелец\nв сети'], ['30', '=1+1', 'админ\nбот'], ['40', '']],
        files: [],
        visible: true
    };
    const rects = () => [1];
    const panel = {
        getClientRects: () => state.visible ? [1] : [],
        querySelectorAll(selector) {
            if (selector === '.peer-title[data-peer-id]')
                return [{dataset: {peerId: state.peerId}, getClientRects: rects}];
            assert.equal(selector, 'a.row[data-peer-id]');
            return state.rows.map(([id, name, status = '']) => ({
                dataset: {peerId: id}, getClientRects: rects,
                innerText: [name, status].filter(Boolean).join('\n'),
                querySelector: () => name ? {textContent: name, innerText: name} : null
            }));
        }
    };
    const context = {
        window: {},
        document: {
            querySelector: () => panel,
            createElement: () => ({click() {state.files.push({name: this.download, text: this.href});}})
        },
        Date: {now: () => state.time},
        Blob: class { constructor(parts) {this.text = parts.join('');} },
        URL: {createObjectURL: blob => blob.text, revokeObjectURL() {}},
        setTimeout() {},
        console: {log() {}, table() {}}
    };
    vm.runInNewContext(source, context);
    return {state, exporter: context.window.jkMembersExport};
}

{
    const {state, exporter: x} = fixture();
    x.begin(3);
    const result = x.capture(3);
    assert.equal(result['Уникальных ID'], 3);
    assert.equal(result['Без имени'], 1);
    assert.equal(result['Кандидатов в боты по подписи'], 1);
    assert.deepEqual(Array.from(x.botCandidates(), m => m.id), [30]);
    x.saveCsv();
    assert.equal(state.files[0].name, 'participants.csv');
    assert.equal(state.files[0].text, '\uFEFFTelegram ID;Имя;Подпись бота (Web K)\r\n"10";"Тест ""Имя""";"Не обнаружена"\r\n"30";"\'=1+1";"Обнаружена"\r\n"40";"";"Не обнаружена"\r\n');
    x.saveJson(-1001234567890, 10, 30, [30]);
    assert.equal(state.files[1].name, 'participants.json');
    assert.deepEqual(JSON.parse(state.files[1].text), {
        chat_id: -1001234567890, owner_id: 10, exported_at: state.time / 1000,
        count_before: 3, count_after: 3,
        members: [{id: 10, is_bot: false}, {id: 30, is_bot: true}, {id: 40, is_bot: false}]
    });
    assert.throws(() => x.saveJson(-1001234567891, 10, 30, [30]));
    assert.throws(() => x.saveJson(-1001234567890, 10, 30, [30, 30]));
    assert.throws(() => x.saveJson(-1001234567890, 10, 30, [30, 99]));
    assert.throws(() => x.saveJson(-1001234567890, 10, 30, []));
    assert.throws(() => x.saveJson(-1001234567890, 10, 30, [10, 30]));
    assert.throws(() => x.saveJson(-1001234567890, 99, 30, [30]));
    state.time += 1800000;
    x.saveJson(-1001234567890, 10, 30, [30]);
    state.time += 1000;
    assert.throws(() => x.saveJson(-1001234567890, 10, 30, [30]));
    assert.equal(state.files.length, 3);
    x.clear();
    assert.throws(() => x.saveCsv());
}
{
    const {state, exporter: x} = fixture();
    assert.throws(() => x.capture(3));
    x.begin(3);
    state.rows.pop();
    assert.throws(() => x.capture(3));
    assert.throws(() => x.saveCsv());
    state.rows.push(['40', '']);
    x.capture(3);
    x.begin(3);
    assert.throws(() => x.capture(4));
    assert.throws(() => x.saveCsv());
    state.rows[2][0] = '30';
    x.begin(3);
    assert.throws(() => x.capture(3));
    state.rows[2][0] = '-40';
    assert.throws(() => x.capture(3));
    state.rows[2][0] = '40';
    state.peerId = '-1234567891';
    assert.throws(() => x.capture(3));
    assert.equal(state.files.length, 0);
    x.begin(3);
    state.time += 1801000;
    assert.throws(() => x.capture(3));
    state.visible = false;
    assert.throws(() => x.begin(3));
}
{
    const {state, exporter: x} = fixture();
    state.peerId = '-1001234567890';
    x.begin(3);
    x.capture(3);
    x.saveJson(-1001234567890, 10, 30, [30]);
    assert.equal(state.files.length, 1);
}
{
    const {state, exporter: x} = fixture();
    // Имя, содержащее слово «бот», само по себе ничего не доказывает.
    state.rows = [
        ['10', 'бот', 'в сети'],
        ['30', 'бот', 'бот'],
        ['40', 'Имя\nбот', 'был(а) недавно'],
        ['50', 'Robot', 'Bot'],
        ['60', '', 'бот'],
        ['70', 'Тест Bot', 'админ']
    ];
    x.begin(6);
    x.capture(6);
    assert.deepEqual(Array.from(x.botCandidates(), m => m.id), [30, 50]);
    // Подсказки не изменяют явно подтверждённый список для JSON.
    x.saveJson(-1001234567890, 10, 30, [30, 70]);
    assert.deepEqual(JSON.parse(state.files[0].text).members.filter(m => m.is_bot)
        .map(m => m.id), [30, 70]);
    x.clear();
    assert.throws(() => x.botCandidates());
}
console.log('Автономные проверки экспортёра: PASS');
