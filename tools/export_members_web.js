/**
 * @file export_members_web.js
 * @brief Локальная выгрузка состава открытой супергруппы из Telegram Web K.
 * @date 29.11.2026
 *
 * Читает только DOM списка участников. Не выполняет сетевые запросы, не читает
 * хранилища авторизации и не изменяет состав группы. Снимок для импорта требует
 * независимой проверки Bot API; признаки ботов для JSON подтверждает администратор.
 */
window.jkMembersExport = (() => {
    'use strict';

    const maxUserId = 2 ** 52;
    const channelOffset = 1000000000000;
    const maxChannelId = 997852516352;
    const maxAge = 1800;
    let started = null;
    let snapshot = null;

    function requireRule(condition, message) {
        if (!condition)
            throw new Error(message);
    }

    function integer(value) {
        if (typeof value === 'number')
            return Number.isSafeInteger(value) ? value : NaN;
        return typeof value === 'string' && /^-?[1-9]\d*$/.test(value)
            && Number.isSafeInteger(Number(value)) ? Number(value) : NaN;
    }

    function userId(value) {
        const id = integer(value);
        requireRule(id > 0 && id < maxUserId, 'Некорректный Telegram ID пользователя.');
        return id;
    }

    function count(value) {
        const n = integer(value);
        requireRule(n > 0, 'Укажите фактическое число участников из заголовка группы.');
        return n;
    }

    function now() {
        return Math.floor(Date.now() / 1000);
    }

    function visible(element) {
        return element.getClientRects().length > 0;
    }

    /**
     * @brief Определить открытую панель по отрицательному ID в заголовке.
     * Не пытаемся угадать группу при изменении разметки или нескольких заголовках.
     */
    function panelIdentity() {
        const panel = document.querySelector('#column-right');
        requireRule(panel && visible(panel), 'Откройте информацию о группе и вкладку «Участники».');
        const ids = new Set([...panel.querySelectorAll('.peer-title[data-peer-id]')]
            .filter(visible)
            .map(element => integer(element.dataset.peerId))
            .filter(id => id < 0));
        requireRule(ids.size === 1, 'Не удалось однозначно определить открытую группу.');
        return { panel, peerId: [...ids][0] };
    }

    /** @brief Зафиксировать счётчик до загрузки списка; прежний снимок аннулируется. */
    function begin(countBefore) {
        started = null;
        snapshot = null;
        const before = count(countBefore);
        const { peerId } = panelIdentity();
        started = { before, peerId, time: now() };
        console.log('Начата выгрузка. Участников до выгрузки:', before);
    }

    /**
     * @brief Найти служебную подпись бота в отображаемом тексте строки.
     * Имя профиля исключаем целиком, в том числе при переносе строк. Если его
     * нельзя отделить, не выдаём предположение о типе аккаунта. Это подсказка
     * для администратора, а не достоверный признак is_bot для импорта.
     */
    function hasBotLabel(row, title) {
        const lines = value => (value || '').split('\n').map(line => line.trim()).filter(Boolean);
        const nameLines = lines(title?.innerText);
        if (!nameLines.length)
            return false;
        const remaining = lines(row.innerText);
        const index = remaining.findIndex((_, i) =>
            nameLines.every((line, j) => remaining[i + j] === line));
        if (index < 0)
            return false;
        remaining.splice(index, nameLines.length);
        return remaining.some(line => /^(бот|bot)$/i.test(line));
    }

    /**
     * @brief Сформировать снимок из одновременно доступных строк текущего списка.
     * Не объединяем строки за несколько проходов: иначе вышедший участник мог бы
     * остаться в накопленном наборе. Пустое имя не является причиной отбросить ID.
     */
    function capture(countAfter) {
        snapshot = null;
        requireRule(started, 'Сначала выполните begin().');
        const after = count(countAfter);
        const { panel, peerId } = panelIdentity();
        requireRule(peerId === started.peerId, 'Открыта другая группа. Начните выгрузку заново.');
        requireRule(after === started.before, 'Число участников изменилось. Начните выгрузку заново.');
        const rows = [...panel.querySelectorAll('a.row[data-peer-id]')].filter(visible);
        requireRule(rows.length === after,
            `Загружено строк ${rows.length} из ${after}. Прокрутите список и повторите capture().`);
        const seen = new Set();
        const members = rows.map(row => {
            const id = userId(row.dataset.peerId);
            requireRule(!seen.has(id), 'Повторяющийся ID. Снимок не сформирован.');
            seen.add(id);
            const title = row.querySelector('.peer-title');
            return { id, name: title?.textContent?.trim() || '', botCandidate: hasBotLabel(row, title) };
        });
        const time = now();
        requireRule(time >= started.time && time - started.time <= maxAge,
            'Время выгрузки превышено или часы изменились. Начните выгрузку заново.');
        snapshot = { peerId, time, before: started.before, after, members };
        started = null;
        const result = {
            'Уникальных ID': members.length,
            'С именем': members.filter(member => member.name).length,
            'Без имени': members.filter(member => !member.name).length,
            'Кандидатов в боты по подписи': members.filter(member => member.botCandidate).length
        };
        console.table(result);
        botCandidates();
        return result;
    }

    function captured() {
        requireRule(snapshot, 'Нет полного снимка. Выполните begin() и capture().');
        return snapshot;
    }

    /** @brief Показать кандидатов для ручной проверки типа аккаунта. */
    function botCandidates() {
        const candidates = captured().members.filter(member => member.botCandidate)
            .map(({id, name}) => ({id, name}));
        console.table(candidates);
        return candidates;
    }

    function download(name, contents, type) {
        const url = URL.createObjectURL(new Blob([contents], { type }));
        const link = document.createElement('a');
        link.href = url;
        link.download = name;
        link.click();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
    }

    function csv(value) {
        value = String(value);
        // Имена профилей поступают извне; не даём таблице выполнить формулу.
        if (/^\s*[=+\-@]/.test(value) || /^[\t\r\n]/.test(value))
            value = "'" + value;
        return '"' + value.replace(/"/g, '""') + '"';
    }

    /** @brief Сохранить таблицу для просмотра, а не для штатного импорта. */
    function saveCsv() {
        const { members } = captured();
        const lines = ['Telegram ID;Имя;Подпись бота (Web K)', ...members.map(m =>
            `${csv(m.id)};${csv(m.name)};${csv(m.botCandidate ? 'Обнаружена' : 'Не обнаружена')}`)];
        download('participants.csv', '\uFEFF' + lines.join('\r\n') + '\r\n', 'text/csv;charset=utf-8');
        console.log('CSV сформирован. Проверьте сохранение файла в браузере.');
    }

    /**
     * @brief Подготовить JSON существующего формата --import.
     * @param chatId Подтверждённый Bot API group_id из конфигурации.
     * @param ownerId Подтверждённый owner_id.
     * @param botId ID нашего бота из getMe.
     * @param botIds Полный, явно проверенный администратором список аккаунтов-ботов.
     * Идентификатор группы Web K сверяем, но не используем как источник конфигурации.
     * Кандидаты из DOM не подменяют подтверждённый список botIds.
     */
    function saveJson(chatId, ownerId, botId, botIds) {
        const data = captured();
        const time = now();
        requireRule(time >= data.time && time - data.time <= maxAge,
            'Снимок устарел или часы изменились. Выполните новую выгрузку.');
        const chat = integer(chatId);
        requireRule(chat < -channelOffset && chat >= -(channelOffset + maxChannelId),
            'Укажите Bot API ID целевой супергруппы из конфигурации.');
        requireRule(data.peerId === chat || data.peerId === chat + channelOffset,
            'ID открытой группы не совпадает с указанной супергруппой.');
        const owner = userId(ownerId);
        const bot = userId(botId);
        requireRule(Array.isArray(botIds), 'Явно укажите полный список ID ботов.');
        const bots = new Set(botIds.map(userId));
        const ids = new Set(data.members.map(member => member.id));
        requireRule(bots.size === botIds.length && [...bots].every(id => ids.has(id)),
            'Список ботов содержит повтор или ID вне снимка.');
        requireRule(ids.has(owner) && !bots.has(owner) && bots.has(bot),
            'Не найден владелец или наш бот; проверьте список ботов.');
        const payload = {
            chat_id: chat,
            owner_id: owner,
            exported_at: data.time,
            count_before: data.before,
            count_after: data.after,
            members: data.members.map(member => ({ id: member.id, is_bot: bots.has(member.id) }))
        };
        download('participants.json', JSON.stringify(payload, null, 2) + '\n', 'application/json;charset=utf-8');
        console.log('JSON сформирован. Полнота и признаки ботов требуют проверки при импорте.');
    }

    function clear() {
        started = null;
        snapshot = null;
    }

    return Object.freeze({ begin, capture, botCandidates, saveCsv, saveJson, clear });
})();
console.log('Экспорт готов: jkMembersExport.begin(число_участников)');
