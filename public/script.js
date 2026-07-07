const API_BASE = ''; //прокся так что пустует
const state = {
    allUsers: [],
    selectedUserId: null,
    selectedUserFingers: null,
    isLoading: false,
    deptMap: {}, // карта отделов { cpt: { id, title, ... } }
    scanSteps: [],
    scanStep: 0,
    isScanning: false,
    syncVisible: false,
    pendingUserId: null
};

const $ = (sel) => document.querySelector(sel);
const $$ = (sel) => document.querySelectorAll(sel);

const deptTree = $('#deptTree');
const userCardName = $('#userCardName');
const userCardId = $('#userCardId');
const fingerprintList = $('#fingerprintList');
const btnScanFinger = $('#btnScanFinger');
const btnSyncUsers = $('#btnSyncUsers');
const btnDeleteUser = $('#btnDeleteUser');
const btnDeleteUnused = $('#btnDeleteUnused');
const btnPing = $('#btnPing');
const statusDot = $('#statusDot');
const statusText = $('#statusText');
const toast = $('#toast');
const scanModal = $('#fingerprintModal');
const scanModalTitle = $('#scanModalTitle');
const scanModalMessage = $('#scanModalMessage');
const scanModalHint = $('#scanModalHint');
const scanModalStatus = $('#scanModalStatus');
const scanModalPrimaryBtn = $('#scanModalPrimaryBtn');
const scanModalSecondaryBtn = $('#scanModalSecondaryBtn');
const scanModalClose = $('#scanModalClose');
const scanModalIllustration = $('#scanModalIllustration');
const scanModalImageWrap = $('#scanModalImageWrap');
const scanProgressSteps = $('#scanProgressSteps');
const scanResultSummary = $('#scanResultSummary');

$$('.tab-btn').forEach(btn => {
    btn.addEventListener('click', function() {
        $$('.tab-btn').forEach(b => b.classList.remove('active'));
        this.classList.add('active');

        const tabId = this.dataset.tab;
        $$('.tab-content').forEach(c => c.classList.remove('active'));
        const target = document.getElementById('tab-' + tabId);
        if (target) target.classList.add('active');

        if (tabId === 'users' && state.allUsers.length === 0) {
            loadAllUsers();
        }
    });
});

let toastTimeout = null;

function setModalVisible(visible) {
    if (!scanModal) return;
    scanModal.hidden = !visible;
    document.body.classList.toggle('modal-open', visible);
    if (!visible) {
        resetScanModal();
    }
}

function showToast(message, type = 'info') {
    toast.textContent = message;
    toast.className = 'toast ' + type;
    void toast.offsetWidth;
    toast.classList.add('show');

    clearTimeout(toastTimeout);
    toastTimeout = setTimeout(() => {
        toast.classList.remove('show');
    }, 4000);
}

async function checkPing() {
    try {
        const resp = await fetch(API_BASE + '/ping');
        if (resp.ok) {
            const data = await resp.json();
            statusDot.className = 'status-dot online';
            statusText.textContent = 'Онлайн';
            return true;
        } else {
            throw new Error('HTTP ' + resp.status);
        }
    } catch (e) {
        statusDot.className = 'status-dot offline';
        statusText.textContent = 'Офлайн';
        return false;
    }
}

async function loadAllUsers() {
    if (state.isLoading) return;
    state.isLoading = true;

    try {
        const resp = await fetch(API_BASE + '/enroll/getAllUsers');
        if (!resp.ok) throw new Error('HTTP ' + resp.status);

        const data = await resp.json();
        if (data.status !== 'success') {
            throw new Error(data.message || 'Ошибка сервера');
        }

        const usersData = data.data || {};
        const users = Array.isArray(usersData) ? usersData : Object.values(usersData);

        const depts = users.filter(item => item.is_group).sort((a, b) => a.id - b.id);
        
        state.deptMap = {};

        depts.forEach((dept, index) => {
            const cpt = String(index + 1);
            state.deptMap[cpt] = {
                id: dept.id,
                title: dept.title,
                is_group: true
            };
        });
        state.allUsers = users;
        
        renderDeptTree(state.allUsers);

        if (state.selectedUserId) {
            const stillExists = state.allUsers.some(u => u.id === state.selectedUserId);
            if (!stillExists) {
                state.selectedUserId = null;
                state.selectedUserFingers = null;
                clearUserCard();
            } else {
                loadUserFingers(state.selectedUserId);
            }
        }

        showToast('Загружено ' + state.allUsers.length + ' записей', 'success');
    } catch (e) {
        console.error('loadAllUsers error:', e);
        showToast('Ошибка загрузки пользователей: ' + e.message, 'error');
        deptTree.innerHTML = `
            <div class="empty-state">
                <div class="icon">×</div>
                <p>Ошибка загрузки</p>
                <button class="btn btn-small mt-10" onclick="loadAllUsers()">Повторить</button>
            </div>
        `;
    } finally {
        state.isLoading = false;
    }
}

function renderDeptTree(users) {
    const groups = {};
    const usersWithoutDept = [];

    users.forEach(user => {
        if (user.is_group) {
            return;
        }

        const cpt = user.cpt || 0;
        
        if (cpt === 0) {
            usersWithoutDept.push(user);
        } else {
            const cptKey = String(cpt);
            if (!groups[cptKey]) {
                groups[cptKey] = [];
            }
            groups[cptKey].push(user);
        }
    });

    let html = '';

    const sortedCpts = Object.keys(groups).sort((a, b) => {
        const deptA = state.deptMap[a] || { title: 'Отдел ' + a };
        const deptB = state.deptMap[b] || { title: 'Отдел ' + b };
        return deptA.title.localeCompare(deptB.title);
    });

    if (sortedCpts.length === 0 && usersWithoutDept.length === 0) {
        deptTree.innerHTML = `
            <div class="empty-state">
                <p>Нет пользователей</p>
            </div>
        `;
        return;
    }

    sortedCpts.forEach(cpt => {
        const deptInfo = state.deptMap[cpt] || { title: 'Отдел ' + cpt };
        const deptTitle = deptInfo.title;
        const childCount = groups[cpt].length;

        html += `
            <div class="dept-item" data-dept="${cpt}">
                <span class="icon"><img src="assets/icons/folder.png" alt="Папка" width="20" height="20" style="vertical-align:middle;"></span>
                ${deptTitle}
                <span class="count">${childCount}</span>
            </div>
            <div class="user-list" data-dept="${cpt}">
        `;

        const sortedChildren = groups[cpt].sort((a, b) => a.id - b.id);
        sortedChildren.forEach(user => {
            const isSelected = state.selectedUserId === user.id;
            html += `
                <div class="user-item ${isSelected ? 'selected' : ''}" 
                        data-user-id="${user.id}"
                        onclick="selectUser(${user.id})">
                    <img src="assets/icons/user.png" alt="Пользователь" width="16" height="16" style="vertical-align:middle; margin-right:6px;"> ${user.title || 'Пользователь ' + user.id}
                </div>
            `;
        });

        html += `</div>`;
    });

    if (usersWithoutDept.length > 0) {
        html += `
            <div class="dept-item" data-dept="0">
                <span class="icon"><img src="assets/icons/folder.png" alt="Папка" width="20" height="20" style="vertical-align:middle;"></span>
                Без отдела
                <span class="count">${usersWithoutDept.length}</span>
            </div>
            <div class="user-list" data-dept="0">
        `;
        usersWithoutDept.sort((a, b) => a.id - b.id);
        usersWithoutDept.forEach(user => {
            const isSelected = state.selectedUserId === user.id;
            html += `
                <div class="user-item ${isSelected ? 'selected' : ''}" 
                        data-user-id="${user.id}"
                        onclick="selectUser(${user.id})">
                    <img src="assets/icons/user.png" alt="Пользователь" width="16" height="16" style="vertical-align:middle; margin-right:6px;"> ${user.title || 'Пользователь ' + user.id}
                </div>
            `;
        });
        html += `</div>`;
    }
    
    deptTree.innerHTML = html;

    if (state.selectedUserId) {
        highlightSelectedUser(state.selectedUserId);
    }
}

window.selectUser = async function(userId) {
    if (state.selectedUserId === userId && state.selectedUserFingers) {
        return;
    }

    state.selectedUserId = userId;
    state.selectedUserFingers = null;

    highlightSelectedUser(userId);

    await loadUserFingers(userId);
};

function highlightSelectedUser(userId) {
    $$('.user-item').forEach(el => el.classList.remove('selected'));
    $$('.dept-item').forEach(el => el.classList.remove('selected'));

    const userEl = document.querySelector(`.user-item[data-user-id="${userId}"]`);
    if (userEl) {
        userEl.classList.add('selected');
        const parentList = userEl.closest('.user-list');
        if (parentList) {
            const dept = parentList.dataset.dept;
            const deptEl = document.querySelector(`.dept-item[data-dept="${dept}"]`);
            if (deptEl) deptEl.classList.add('selected');
        }
    }
    const user = state.allUsers.find(u => u.id === userId);
    if (user) {
        userCardName.textContent = user.title || 'Пользователь ' + user.id;
        userCardId.textContent = 'ID: ' + user.id;
        btnScanFinger.disabled = false;
        btnDeleteUser.disabled = false;
    } else {
        userCardName.textContent = 'Пользователь ' + userId;
        userCardId.textContent = 'ID: ' + userId;
        btnScanFinger.disabled = false;
        btnDeleteUser.disabled = false;
    }
}

function clearUserCard() {
    userCardName.textContent = 'Выберите пользователя';
    userCardId.textContent = 'ID: —';
    btnScanFinger.disabled = true;
    btnDeleteUser.disabled = true;
    setSyncButtonVisible(false);
    fingerprintList.innerHTML = `
        <div class="empty-state">
            <p>Выберите пользователя, чтобы увидеть отпечатки</p>
        </div>
    `;
}

async function loadUserFingers(userId) {
    if (!userId) return;

    fingerprintList.innerHTML = `
        <div class="empty-state">
            <div class="loader"></div>
            <p>Загрузка..</p>
        </div>
    `;

    try {
        const resp = await fetch(API_BASE + '/enroll/loadFP?id=' + userId);
        if (!resp.ok) throw new Error('HTTP ' + resp.status);

        const data = await resp.json();
        if (data.status !== 'success') {
            throw new Error(data.message || 'Ошибка сервера');
        }

        state.selectedUserFingers = data.data || [];
        renderFingerprints(state.selectedUserFingers, userId);
    } catch (e) {
        console.error('loadUserFingers error:', e);
        showToast('Ошибка загрузки отпечатков: ' + e.message, 'error');
        fingerprintList.innerHTML = `
            <div class="empty-state">
                <div class="icon">×</div>
                <p>Ошибка загрузки отпечатков</p>
                <button class="btn btn-small mt-10" onclick="loadUserFingers(${userId})">Повторить</button>
            </div>
        `;
    }
}

function renderFingerprints(fingerData, userId) {
    if (!fingerData || fingerData.length === 0) {
        fingerprintList.innerHTML = `
            <div class="empty-state">
                <p>У пользователя нет отпечатков</p>
            </div>
        `;
        return;
    }

    let html = '';
    fingerData.forEach(fp => {
        const fingerId = fp.id || '?';
        const fp1 = fp.fingerPrint1 || null;
        const fp2 = fp.fingerPrint2 || null;

        const hasFp1 = fp1 && fp1.template;
        const hasFp2 = fp2 && fp2.template;

        const img1Data = fp1 && fp1.image && fp1.image.data ? fp1.image.data : null;
        const img2Data = fp2 && fp2.image && fp2.image.data ? fp2.image.data : null;
        const img1Format = fp1 && fp1.image && fp1.image.format ? fp1.image.format : 'jpg';
        const img2Format = fp2 && fp2.image && fp2.image.format ? fp2.image.format : 'jpg';

        html += `
            <div class="fingerprint-item">
                <div class="fingerprint-info">
                    <span class="finger-icon"><img src="assets/icons/fingerprint.png" alt="Отпечаток" width="20" height="20" style="vertical-align:middle;"></span>
                    <span class="finger-id">Палец #${fingerId}</span>
                    ${hasFp1 ? '<span class="finger-detail">· Шаблон 1 ✓</span>' : '<span class="finger-detail">· Шаблон 1 ×</span>'}
                    ${hasFp2 ? '<span class="finger-detail">· Шаблон 2 ✓</span>' : '<span class="finger-detail">· Шаблон 2 ×</span>'}
                </div>
                <div class="fingerprint-actions">
                    <button class="btn btn-danger btn-small" onclick="deleteFingerprint(${userId}, ${fingerId})">
                        <img src="assets/icons/trash.png" alt="Удалить" width="16" height="16" style="vertical-align:middle;">
                    </button>
                </div>
            </div>
            <div class="fingerprint-images">
                ${img1Data ? `<div class="fingerprint-image"><img src="data:image/${img1Format};base64,${img1Data}" alt="Отпечаток 1" /></div>` : ''}
                ${img2Data ? `<div class="fingerprint-image"><img src="data:image/${img2Format};base64,${img2Data}" alt="Отпечаток 2" /></div>` : ''}
            </div>
        `;
    });

    fingerprintList.innerHTML = html;
}

window.deleteFingerprint = function(userId, fingerId) { //заглушка раз
    showToast(`Удаление отпечатка #${fingerId} у пользователя ${userId}`, 'info');
};

btnDeleteUser.addEventListener('click', function() { //заглушка два
    if (!state.selectedUserId) return;
    if (!confirm('Удалить пользователя ID ' + state.selectedUserId + '?')) return;
    showToast(`Удаление пользователя ${state.selectedUserId}`, 'info');
});

function setSyncButtonVisible(visible) {
    state.syncVisible = visible;
    btnSyncUsers.style.display = visible ? 'inline-flex' : 'none';
}

function resolveAssetUrl(assetPath) {
    try {
        return new URL(assetPath, window.location.href).href;
    } catch (e) {
        return assetPath;
    }
}

function setScanModalIllustration(mode) {
    if (!scanModalIllustration) return;

    const assetPath = mode === 'scanning'
        ? 'assets/icons/bioentryp2-greenblink.gif'
        : 'assets/icons/bioentryp2.png';

    scanModalIllustration.setAttribute('src', resolveAssetUrl(assetPath));
    scanModalIllustration.setAttribute('loading', 'eager');
}

function renderScanProgress(stepCount) {
    if (!scanProgressSteps) return;
    const steps = [
        { label: 'Сканирование', done: stepCount >= 1, active: stepCount === 0 },
        { label: 'Сохранение', done: stepCount >= 2, active: stepCount === 1 },
        { label: 'Синхронизация', done: stepCount >= 2, active: stepCount === 2 }
    ];

    scanProgressSteps.innerHTML = steps.map(step => {
        const classes = ['step-pill'];
        if (step.done) classes.push('done');
        if (step.active) classes.push('active');
        return `<div class="${classes.join(' ')}">${step.label}</div>`;
    }).join('');
}

function renderScanSummary(scanResults) {
    if (!scanResultSummary) return;
    if (!Array.isArray(scanResults) || scanResults.length === 0) {
        scanResultSummary.hidden = true;
        scanResultSummary.innerHTML = '';
        return;
    }

    const latest = scanResults[scanResults.length - 1];
    const prints = Array.isArray(latest?.prints) ? latest.prints : [];
    const rows = prints.map(print => {
        const label = print?.finger_print_id === 2 ? 'Отпечаток 2' : 'Отпечаток 1';
        const score = print?.fp_score ?? print?.score ?? '-';
        const imageData = print?.fp_image_data ?? print?.image?.data ?? '';
        const imageFormat = print?.fp_image_format ?? print?.image?.format ?? 'jpeg';
        const imageMarkup = imageData
            ? `<div class="scan-result-image"><img src="data:image/${imageFormat};base64,${imageData}" alt="${label}" /></div>`
            : '';

        return `
            <div class="scan-result-item">
                <span class="scan-result-label">${label}</span>
                <span class="scan-result-score">score ${score}</span>
            </div>
            ${imageMarkup}
        `;
    }).join('');

    scanResultSummary.hidden = false;
    scanResultSummary.innerHTML = `<div class="scan-result-title">Результат скана</div><div class="scan-result-images">${rows}</div>`;
}

function buildScanPayloads(scanResults) {
    return (Array.isArray(scanResults) ? scanResults : []).flatMap(step => {
        const prints = Array.isArray(step?.prints) ? step.prints : [];
        return prints.map(print => ({
            id_user: step?.id_user ?? state.pendingUserId,
            finger_id: step?.finger_id ?? 1,
            finger_print_id: print?.finger_print_id ?? 1,
            fp_retcode: print?.fp_retcode ?? 1,
            fp_score: print?.fp_score ?? print?.score ?? 0,
            fp_template: print?.fp_template ?? print?.template ?? '',
            fp_image_width: print?.fp_image_width ?? print?.image?.width ?? 0,
            fp_image_height: print?.fp_image_height ?? print?.image?.height ?? 0,
            fp_image_format: print?.fp_image_format ?? print?.image?.format ?? 'jpg',
            fp_image_data: print?.fp_image_data ?? print?.image?.data ?? ''
        }));
    });
}

function resetScanModal() {
    state.scanSteps = [];
    state.scanStep = 0;
    state.isScanning = false;
    state.pendingUserId = null;
    setSyncButtonVisible(false);
    if (scanModalStatus) scanModalStatus.textContent = '';
    if (scanModalPrimaryBtn) {
        scanModalPrimaryBtn.disabled = false;
        scanModalPrimaryBtn.textContent = 'Начать';
    }
    if (scanModalSecondaryBtn) scanModalSecondaryBtn.textContent = 'Отмена';
    if (scanModalTitle) scanModalTitle.textContent = 'Сканирование отпечатка';
    if (scanModalMessage) scanModalMessage.textContent = 'Подготовьтесь к первому приложению пальца';
    if (scanModalHint) scanModalHint.textContent = 'Задержите дыхание и приложите палец';
    setScanModalIllustration('idle');
    renderScanProgress(0);
    renderScanSummary([]);
}

async function saveAndSyncUserScans(userId) {
    if (!userId || !Array.isArray(state.scanSteps) || state.scanSteps.length === 0) {
        showToast('Сначала выполните два скана', 'info');
        return false;
    }

    if (scanModalStatus) scanModalStatus.textContent = 'Сохранение...';
    if (scanModalMessage) scanModalMessage.textContent = 'Сохраняем отпечатки и отправляем их на устройство';
    if (scanModalHint) scanModalHint.textContent = 'Пожалуйста, подождите';
    renderScanProgress(2);

    try {
        const saveResp = await fetch(API_BASE + '/enroll/scanToDb', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({
                userId,
                scans: buildScanPayloads(state.scanSteps)
            })
        });
        if (!saveResp.ok) {
            const errorBody = await saveResp.json().catch(() => ({}));
            throw new Error(errorBody.message || errorBody.error || 'Ошибка сохранения данных');
        }

        const resp = await fetch(API_BASE + '/enroll/sync?all=false', { method: 'POST' });
        if (!resp.ok) {
            const errorBody = await resp.json().catch(() => ({}));
            throw new Error(errorBody.message || errorBody.error || 'Ошибка синхронизации');
        }

        state.scanSteps = [];
        setSyncButtonVisible(false);
        renderScanProgress(3);
        if (scanModalStatus) scanModalStatus.textContent = 'Сохранение завершено';
        if (scanModalMessage) scanModalMessage.textContent = 'Данные успешно сохранены и отправлены на устройство';
        if (scanModalHint) scanModalHint.textContent = 'Можете закрыть окно';
        showToast('Сохранение и синхронизация запущены', 'success');
        await loadAllUsers();
        return true;
    } catch (e) {
        console.error('saveAndSyncUserScans error:', e);
        if (scanModalStatus) scanModalStatus.textContent = e.message;
        if (scanModalMessage) scanModalMessage.textContent = 'Не удалось сохранить данные.';
        if (scanModalHint) scanModalHint.textContent = 'Проверьте соединение и повторите попытку';
        showToast('Ошибка синхронизации: ' + e.message, 'error');
        throw e;
    }
}

function openScanModal(userId) {
    if (!userId || !scanModal) return;
    state.selectedUserId = userId;
    resetScanModal();
    scanModal.dataset.userId = String(userId);
    setModalVisible(true);
}

function closeScanModal() {
    if (!scanModal) return;
    scanModal.dataset.userId = '';
    setModalVisible(false);
}

async function runScanStep() {
    const userId = Number(scanModal.dataset.userId || state.selectedUserId);
    if (!userId || state.isScanning) return;

    state.isScanning = true;
    state.pendingUserId = userId;
    scanModalPrimaryBtn.disabled = true;
    scanModalSecondaryBtn.disabled = true;
    scanModalStatus.textContent = 'Сканирование';
    setScanModalIllustration('scanning');

    try {
        scanModalMessage.textContent = 'Приложите палец к сенсору';
        scanModalHint.textContent = 'Следуйте подсказкам и держите палец ровно';

        const resp = await fetch(API_BASE + '/enroll/scanNewUser?id=' + userId, { method: 'POST' });
        if (!resp.ok) {
            const errorBody = await resp.json().catch(() => ({}));
            throw new Error(errorBody.message || errorBody.error || 'Ошибка сканирования');
        }

        const data = await resp.json();
        if (data.status !== 'success') {
            throw new Error(data.message || 'Ошибка сканирования');
        }

        state.scanSteps = [data];
        state.scanStep = 1;
        setScanModalIllustration('idle');
        renderScanProgress(1);
        renderScanSummary(state.scanSteps);
        setSyncButtonVisible(true);
        scanModalStatus.textContent = 'Сканирование завершено';
        scanModalMessage.textContent = 'Оба отпечатка получены. Их можно сохранить и синхронизировать';
        scanModalHint.textContent = 'Нажмите Сохранить, чтобы отправить данные';
        scanModalPrimaryBtn.textContent = 'Сохранить';
        scanModalPrimaryBtn.disabled = false;
        scanModalSecondaryBtn.disabled = false;
        showToast('Сканирование завершено', 'success');
        await loadUserFingers(userId);
    } catch (e) {
        console.error('runScanStep error:', e);
        setScanModalIllustration('idle');
        scanModalStatus.textContent = e.message;
        scanModalMessage.textContent = 'Не удалось завершить сканирование.';
        scanModalHint.textContent = 'Попробуйте ещё раз, задержав дыхание и правильно приложив палец';
        scanModalPrimaryBtn.textContent = 'Повторить';
        scanModalPrimaryBtn.disabled = false;
        scanModalSecondaryBtn.disabled = false;
        showToast('Ошибка сканирования: ' + e.message, 'error');
    } finally {
        state.isScanning = false;
    }
}

if (btnScanFinger) {
    btnScanFinger.addEventListener('click', function() {
        if (!state.selectedUserId) return;
        openScanModal(state.selectedUserId);
    });
}

if (scanModal) {
    scanModal.addEventListener('click', function(event) {
        if (event.target === scanModal) {
            closeScanModal();
        }
    });
}

document.addEventListener('keydown', function(event) {
    if (event.key === 'Escape' && scanModal && !scanModal.hidden) {
        closeScanModal();
    }
});

if (scanModalPrimaryBtn) {
    scanModalPrimaryBtn.addEventListener('click', async function() {
        if (scanModal && scanModal.hidden) return;
        if (scanModalPrimaryBtn.textContent === 'Сохранить') {
            const userId = Number(scanModal.dataset.userId || state.selectedUserId);
            scanModalPrimaryBtn.disabled = true;
            scanModalSecondaryBtn.disabled = true;
            try {
                const saved = await saveAndSyncUserScans(userId);
                if (saved) {
                    closeScanModal();
                }
            } finally {
                scanModalPrimaryBtn.disabled = false;
                scanModalSecondaryBtn.disabled = false;
            }
            return;
        }
        runScanStep();
    });
}

if (scanModalSecondaryBtn) {
    scanModalSecondaryBtn.addEventListener('click', function() {
        if (scanModal && scanModal.hidden) return;
        closeScanModal();
    });
}

if (scanModalClose) {
    scanModalClose.addEventListener('click', closeScanModal);
}

if (btnSyncUsers) {
    btnSyncUsers.addEventListener('click', async function() {
        const userId = Number(scanModal.dataset.userId || state.selectedUserId);
        try {
            await saveAndSyncUserScans(userId);
        } catch (e) {
            console.error('syncUsers error:', e);
        }
    });
}

if (btnDeleteUnused) {
    btnDeleteUnused.addEventListener('click', function() { //заглушка четыре
    if (!confirm('Удалить всех неиспользуемых пользователей с устройства?')) return;
    showToast(`Удаление неиспользуемых пользователей`, 'info');
});
}

if (btnPing) {
    btnPing.addEventListener('click', async function() {
    const ok = await checkPing();
    showToast(ok ? 'Сервер онлайн' : 'Сервер оффлайн', ok ? 'success' : 'error');
});
}

async function init() {
    await checkPing();
    await loadAllUsers();

    const params = new URLSearchParams(window.location.search);
    const userIdParam = params.get('user');
    if (userIdParam) {
        const userId = parseInt(userIdParam);
        if (!isNaN(userId)) {
            if (state.allUsers.some(u => u.id === userId)) {
                selectUser(userId);
            }
        }
    }

    setInterval(checkPing, 30000);
}

init().catch(console.error);