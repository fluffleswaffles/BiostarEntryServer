const API_BASE = ''; //прокся так что пустует
const state = {
    allUsers: [],
    selectedUserId: null,
    selectedUserFingers: null,
    selectedUserCards: [],
    isLoading: false,
    deptMap: {},
    scanSteps: [],
    scanStep: 0,
    isScanning: false,
    syncVisible: false,
    pendingUserId: null,
    activeScanMode: 'fingerprints',
    pendingCardData: null
};

const $ = (sel) => document.querySelector(sel);
const $$ = (sel) => document.querySelectorAll(sel);

const deptTree = $('#deptTree');
const userCardName = $('#userCardName');
const userCardId = $('#userCardId');
const fingerprintList = $('#fingerprintList');
const cardsList = $('#cardsList');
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
const scanProgressSteps = $('#scanProgressSteps');
const scanResultSummary = $('#scanResultSummary');
const scanModeTabs = $$('.scan-mode-tab');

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
    if (!toast) return;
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
            statusDot.className = 'status-dot online';
            statusText.textContent = 'Онлайн';
            return true;
        }
        throw new Error('HTTP ' + resp.status);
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
                state.selectedUserCards = [];
                clearUserCard();
            } else {
                await Promise.all([
                    loadUserFingers(state.selectedUserId),
                    loadUserCards(state.selectedUserId)
                ]);
            }
        }

        showToast('Загружено ' + state.allUsers.length + ' записей', 'success');
    } catch (e) {
        console.error('loadAllUsers error:', e);
        showToast('Ошибка загрузки пользователей: ' + e.message, 'error');
        if (deptTree) {
            deptTree.innerHTML = `
                <div class="empty-state">
                    <div class="icon">×</div>
                    <p>Ошибка загрузки</p>
                    <button class="btn btn-small mt-10" onclick="loadAllUsers()">Повторить</button>
                </div>
            `;
        }
    } finally {
        state.isLoading = false;
    }
}

function renderDeptTree(users) {
    const groups = {};
    const usersWithoutDept = [];

    users.forEach(user => {
        if (user.is_group) return;

        const cpt = user.cpt || 0;
        if (cpt === 0) {
            usersWithoutDept.push(user);
        } else {
            const cptKey = String(cpt);
            if (!groups[cptKey]) groups[cptKey] = [];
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
        if (deptTree) {
            deptTree.innerHTML = `
                <div class="empty-state">
                    <p>Нет пользователей</p>
                </div>
            `;
        }
        return;
    }

    sortedCpts.forEach(cpt => {
        const deptInfo = state.deptMap[cpt] || { title: 'Отдел ' + cpt };
        const deptTitle = deptInfo.title;
        const childCount = groups[cpt].length;

        html += `
            <div class="dept-item" data-dept="${cpt}">
                <span class="icon"><img src="assets/icons/folder.webp" alt="Папка" width="20" height="20" style="vertical-align:middle;"></span>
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
                    <img src="assets/icons/user.webp" alt="Пользователь" width="16" height="16" style="vertical-align:middle; margin-right:6px;"> ${user.title || 'Пользователь ' + user.id}
                </div>
            `;
        });

        html += `</div>`;
    });

    if (usersWithoutDept.length > 0) {
        html += `
            <div class="dept-item" data-dept="0">
                <span class="icon"><img src="assets/icons/folder.webp" alt="Папка" width="20" height="20" style="vertical-align:middle;"></span>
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
                    <img src="assets/icons/user.webp" alt="Пользователь" width="16" height="16" style="vertical-align:middle; margin-right:6px;"> ${user.title || 'Пользователь ' + user.id}
                </div>
            `;
        });
        html += `</div>`;
    }

    if (deptTree) {
        deptTree.innerHTML = html;
    }

    if (state.selectedUserId) {
        highlightSelectedUser(state.selectedUserId);
    }
}

window.selectUser = async function(userId) {
    if (state.selectedUserId === userId && state.selectedUserFingers && state.selectedUserCards) {
        return;
    }

    state.selectedUserId = userId;
    state.selectedUserFingers = null;
    state.selectedUserCards = [];

    highlightSelectedUser(userId);

    await Promise.all([
        loadUserFingers(userId),
        loadUserCards(userId)
    ]);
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
    if (fingerprintList) {
        fingerprintList.innerHTML = `
            <div class="empty-state">
                <p>Выберите пользователя, чтобы увидеть отпечатки</p>
            </div>
        `;
    }
    if (cardsList) {
        cardsList.innerHTML = `
            <div class="empty-state">
                <p>Выберите пользователя, чтобы увидеть ключи</p>
            </div>
        `;
    }
}

async function loadUserFingers(userId) {
    if (!userId || !fingerprintList) return;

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
    if (!fingerprintList) return;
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
                    <span class="finger-icon"><img src="assets/icons/fingerprint.webp" alt="Отпечаток" width="20" height="20" style="vertical-align:middle;"></span>
                    <span class="finger-id">Палец #${fingerId}</span>
                    ${hasFp1 ? '<span class="finger-detail">· Шаблон 1 ✓</span>' : '<span class="finger-detail">· Шаблон 1 ×</span>'}
                    ${hasFp2 ? '<span class="finger-detail">· Шаблон 2 ✓</span>' : '<span class="finger-detail">· Шаблон 2 ×</span>'}
                </div>
                <div class="fingerprint-actions">
                    <button class="btn btn-danger btn-small" onclick="deleteFingerprint(${userId}, ${fingerId})">
                        <img src="assets/icons/trash.webp" alt="Удалить" width="16" height="16" style="vertical-align:middle;">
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

async function loadUserCards(userId) {
    if (!userId || !cardsList) return;

    cardsList.innerHTML = `
        <div class="empty-state">
            <div class="loader"></div>
            <p>Загрузка..</p>
        </div>
    `;

    try {
        const resp = await fetch(API_BASE + '/enroll/loadCards?id=' + userId);
        if (!resp.ok) throw new Error('HTTP ' + resp.status);

        const data = await resp.json();
        if (data.status !== 'success') {
            throw new Error(data.message || 'Ошибка сервера');
        }

        const cardItems = Array.isArray(data.data) ? data.data : [];
        state.selectedUserCards = cardItems;
        renderCards(cardItems);
    } catch (e) {
        console.error('loadUserCards error:', e);
        showToast('Ошибка загрузки ключей: ' + e.message, 'error');
        cardsList.innerHTML = `
            <div class="empty-state">
                <div class="icon">×</div>
                <p>Ошибка загрузки ключей</p>
                <button class="btn btn-small mt-10" onclick="loadUserCards(${userId})">Повторить</button>
            </div>
        `;
    }
}

function renderCards(cardItems) {
    if (!cardsList) return;
    if (!cardItems || cardItems.length === 0) {
        cardsList.innerHTML = `
            <div class="empty-state">
                <p>У пользователя нет ключей</p>
            </div>
        `;
        return;
    }

    const userId = state.selectedUserId;
    const html = cardItems.map(card => {
        const smartcardId = card.smartcard_id ?? card.user_card_id ?? '?';
        const count = card.user_card_count ?? 0;
        const header = card.smartcard_header || '—';
        return `
            <div class="card-item">
                <div class="card-info">
                    <span class="card-icon"><img src="assets/icons/keycard.webp" alt="Ключ" width="20" height="20" style="vertical-align:middle;"></span>
                    <span class="card-id">Ключ #${smartcardId}</span>
                    <span class="card-detail">· Smartcard ID: ${smartcardId}</span>
                    <span class="card-detail">· Ключей: ${count}</span>
                    <span class="card-detail">· ${header}</span>
                </div>
                <div class="card-actions">
                    <button class="btn btn-danger btn-small" onclick="deleteKeycard(${userId}, ${smartcardId})">
                        <img src="assets/icons/trash.webp" alt="Удалить" width="16" height="16" style="vertical-align:middle;">
                    </button>
                </div>
            </div>
        `;
    }).join('');

    cardsList.innerHTML = html;
}

window.deleteFingerprint = async function(userId, fingerId) {
    if (!confirm(`Удалить отпечаток #${fingerId} у пользователя ${userId}?`)) return;
    try {
        const deleteResp = await fetch(API_BASE + `/enroll/deleteFingerprint?id=${userId}&fp_id=${fingerId}`, { method: 'DELETE' });
        if (!deleteResp.ok) {
            const err = await deleteResp.json().catch(() => ({}));
            throw new Error(err.message || err.error || 'Ошибка удаления отпечатка');
        }
        showToast('Отпечаток удалён из базы, синхронизация с устройством', 'info');

        const syncResp = await fetch(API_BASE + '/enroll/sync?all=false', { method: 'POST' });
        if (!syncResp.ok) {
            const err = await syncResp.json().catch(() => ({}));
            throw new Error(err.message || err.error || 'Ошибка синхронизации');
        }

        showToast('Отпечаток удален и устройство синхронизировано', 'success');
        await loadUserFingers(userId);
    } catch (e) {
        console.error('deleteFingerprint error:', e);
        showToast('Ошибка удаления отпечатка: ' + e.message, 'error');
    }
};

window.deleteKeycard = async function(userId, keycardId) {
    if (!confirm(`Удалить ключ #${keycardId} у пользователя ${userId}?`)) return;
    try {
        const deleteResp = await fetch(API_BASE + `/enroll/deleteKeycard?id=${userId}&kc_id=${keycardId}`, { method: 'DELETE' });
        if (!deleteResp.ok) {
            const err = await deleteResp.json().catch(() => ({}));
            throw new Error(err.message || err.error || 'Ошибка удаления ключа');
        }
        showToast('Ключ удален из базы, синхронизация с устройством...', 'info');
        const syncResp = await fetch(API_BASE + '/enroll/sync?all=false', { method: 'POST' });
        if (!syncResp.ok) {
            const err = await syncResp.json().catch(() => ({}));
            throw new Error(err.message || err.error || 'Ошибка синхронизации');
        }

        showToast('Ключ удален и устройство синхронизировано', 'success');
        await loadUserCards(userId);
    } catch (e) {
        console.error('deleteKeycard error:', e);
        showToast('Ошибка удаления ключа: ' + e.message, 'error');
    }
};

if (btnDeleteUser) {
    btnDeleteUser.addEventListener('click', async function() {
        if (!state.selectedUserId) return;
        if (!confirm('Удалить пользователя ID ' + state.selectedUserId + '?')) return;
        const userId = state.selectedUserId;
        try {
            showToast('Удаление пользователя...', 'info');
            const deleteResp = await fetch(API_BASE + '/enroll/deleteUser?id=' + userId, { method: 'DELETE' });
            if (!deleteResp.ok) {
                const err = await deleteResp.json().catch(() => ({}));
                throw new Error(err.message || err.error || 'Ошибка удаления пользователя');
            }
            showToast('Пользователь удален', 'success');
            state.selectedUserId = null;
            state.selectedUserFingers = null;
            state.selectedUserCards = [];
            clearUserCard();
            await loadAllUsers();
        } catch (e) {
            console.error('deleteUser error:', e);
            showToast('Ошибка удаления пользователя: ' + e.message, 'error');
        }
    });
}

function setSyncButtonVisible(visible) {
    state.syncVisible = visible;
    if (btnSyncUsers) {
        btnSyncUsers.style.display = visible ? 'inline-flex' : 'none';
    }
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
        : 'assets/icons/bioentryp2.webp';

    scanModalIllustration.setAttribute('src', resolveAssetUrl(assetPath));
    scanModalIllustration.setAttribute('loading', 'eager');
}

function updateScanModalForMode(mode = state.activeScanMode) {
    const isCardMode = mode === 'cards';
    scanModeTabs.forEach(tab => {
        tab.classList.toggle('active', tab.dataset.scanMode === mode);
    });

    if (scanModalTitle) {
        scanModalTitle.textContent = isCardMode ? 'Сканирование ключа' : 'Сканирование отпечатка';
    }
    if (scanModalMessage) {
        scanModalMessage.textContent = isCardMode
            ? 'Нажмите «Начать», чтобы считать карту'
            : 'Подготовьтесь к первому приложению пальца';
    }
    if (scanModalHint) {
        scanModalHint.textContent = isCardMode
            ? 'Приложите карту к считывателю и дождитесь завершения'
            : 'Задержите дыхание и приложите палец';
    }
    if (scanModalStatus) {
        scanModalStatus.textContent = '';
    }
    if (scanModalPrimaryBtn) {
        scanModalPrimaryBtn.textContent = 'Начать';
    }
    if (scanModalSecondaryBtn) {
        scanModalSecondaryBtn.textContent = 'Отмена';
    }
    renderScanProgress(0);
    renderScanSummary([]);
    setScanModalIllustration('idle');
}

function renderScanProgress(stepCount) {
    if (!scanProgressSteps) return;
    const steps = [
        { label: 'Сканирование', done: stepCount >= 1, active: stepCount === 0 },
        { label: 'Сохранение', done: stepCount >= 2, active: stepCount === 1 },
        { label: 'Синхронизация', done: stepCount >= 3, active: stepCount === 2 }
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
    if (state.activeScanMode === 'cards') {
        if (!state.pendingCardData) {
            scanResultSummary.hidden = true;
            scanResultSummary.innerHTML = '';
            return;
        }

        const card = state.pendingCardData;
        scanResultSummary.hidden = false;
        scanResultSummary.innerHTML = `
            <div class="scan-result-title">Ключ сохранён</div>
            <div class="scan-result-item">
                <span class="scan-result-label">Smartcard ID</span>
                <span class="scan-result-score">${card.smartcard_id ?? 1}</span>
            </div>
            <div class="scan-result-item">
                <span class="scan-result-label">Размер</span>
                <span class="scan-result-score">${card.smartcard_data_size ?? 0} байт</span>
            </div>
            <div class="scan-result-item">
                <span class="scan-result-label">Заголовок</span>
                <span class="scan-result-score">${card.smartcard_header || '—'}</span>
            </div>
        `;
        return;
    }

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
    state.pendingCardData = null;
    setSyncButtonVisible(false);
    if (scanModalStatus) scanModalStatus.textContent = '';
    if (scanModalPrimaryBtn) {
        scanModalPrimaryBtn.disabled = false;
        scanModalPrimaryBtn.textContent = 'Начать';
    }
    if (scanModalSecondaryBtn) scanModalSecondaryBtn.textContent = 'Отмена';
    updateScanModalForMode(state.activeScanMode);
}

async function saveAndSyncUserScans(userId) {
    const isCardMode = state.activeScanMode === 'cards';

    if (!userId) {
        showToast('Сначала выберите пользователя', 'info');
        return false;
    }

    if (isCardMode) {
        if (!state.pendingCardData) {
            showToast('Сначала выполните сканирование ключа', 'info');
            return false;
        }
    } else if (!Array.isArray(state.scanSteps) || state.scanSteps.length === 0) {
        showToast('Сначала выполните сканирование отпечатка', 'info');
        return false;
    }

    if (scanModalStatus) scanModalStatus.textContent = 'Сохранение...';
    if (scanModalMessage) scanModalMessage.textContent = isCardMode
        ? 'Сохраняем ключ и отправляем его на устройство'
        : 'Сохраняем отпечатки и отправляем их на устройство';
    if (scanModalHint) scanModalHint.textContent = 'Пожалуйста, подождите';
    renderScanProgress(2);

    try {
        const body = isCardMode
            ? {
                userId,
                cards: [{
                    id_user: String(userId),
                    smartcard_id: state.pendingCardData.smartcard_id ?? 1,
                    smartcard_type: state.pendingCardData.smartcard_type ?? 1,
                    smartcard_header: state.pendingCardData.smartcard_header ?? '',
                    smartcard_data_size: state.pendingCardData.smartcard_data_size ?? 0,
                    smartcard_data: state.pendingCardData.smartcard_data ?? ''
                }]
            }
            : {
                userId,
                scans: buildScanPayloads(state.scanSteps)
            };

        const saveResp = await fetch(API_BASE + '/enroll/scanToDb', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify(body)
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
        state.pendingCardData = null;
        setSyncButtonVisible(false);
        renderScanProgress(3);
        if (scanModalStatus) scanModalStatus.textContent = 'Сохранение завершено';
        if (scanModalMessage) scanModalMessage.textContent = isCardMode
            ? 'Ключ сохранён и отправлен на устройство'
            : 'Данные успешно сохранены и отправлены на устройство';
        if (scanModalHint) scanModalHint.textContent = 'Можете закрыть окно';
        showToast(isCardMode ? 'Ключ сохранён и синхронизирован' : 'Сохранение и синхронизация запущены', 'success');
        await Promise.all([
            loadUserFingers(userId),
            loadUserCards(userId)
        ]);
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
    if (scanModalPrimaryBtn) scanModalPrimaryBtn.disabled = true;
    if (scanModalSecondaryBtn) scanModalSecondaryBtn.disabled = true;
    if (scanModalStatus) scanModalStatus.textContent = 'Сканирование';
    setScanModalIllustration('scanning');

    try {
        if (state.activeScanMode === 'cards') {
            scanModalMessage.textContent = 'Приложите карту к считывателю';
            scanModalHint.textContent = 'Подождите завершения и не убирайте карту';

            const resp = await fetch(API_BASE + '/enroll/scanNewCard?id=' + userId, { method: 'POST' });
            if (!resp.ok) {
                const errorBody = await resp.json().catch(() => ({}));
                throw new Error(errorBody.message || errorBody.error || 'Ошибка сканирования карты');
            }

            const data = await resp.json();
            if (data.status !== 'success') {
                throw new Error(data.message || 'Ошибка сканирования карты');
            }

            state.pendingCardData = {
                id_user: data.id_user,
                smartcard_id: 1,
                smartcard_type: data.smartcard_type ?? 1,
                smartcard_header: data.smartcard_header ?? '',
                smartcard_data_size: data.smartcard_data_size ?? 0,
                smartcard_data: data.smartcard_data ?? ''
            };
            setScanModalIllustration('idle');
            renderScanProgress(1);
            renderScanSummary([]);
            setSyncButtonVisible(true);
            if (scanModalStatus) scanModalStatus.textContent = 'Карта считана';
            if (scanModalMessage) scanModalMessage.textContent = 'Карта готова к сохранению';
            if (scanModalHint) scanModalHint.textContent = 'Нажмите «Продолжить», чтобы сохранить и синхронизировать';
            if (scanModalPrimaryBtn) {
                scanModalPrimaryBtn.textContent = 'Продолжить';
                scanModalPrimaryBtn.disabled = false;
            }
            if (scanModalSecondaryBtn) scanModalSecondaryBtn.disabled = false;
            renderScanSummary([]);
            renderScanSummary([]);
            showToast('Карта считана', 'success');
            return;
        }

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
        if (scanModalStatus) scanModalStatus.textContent = 'Сканирование завершено';
        if (scanModalMessage) scanModalMessage.textContent = 'Оба отпечатка получены. Их можно сохранить и синхронизировать';
        if (scanModalHint) scanModalHint.textContent = 'Нажмите Сохранить, чтобы отправить данные';
        if (scanModalPrimaryBtn) {
            scanModalPrimaryBtn.textContent = 'Сохранить';
            scanModalPrimaryBtn.disabled = false;
        }
        if (scanModalSecondaryBtn) scanModalSecondaryBtn.disabled = false;
        showToast('Сканирование завершено', 'success');
        await loadUserFingers(userId);
    } catch (e) {
        console.error('runScanStep error:', e);
        setScanModalIllustration('idle');
        if (scanModalStatus) scanModalStatus.textContent = e.message;
        if (scanModalMessage) scanModalMessage.textContent = 'Не удалось завершить сканирование.';
        if (scanModalHint) scanModalHint.textContent = state.activeScanMode === 'cards'
            ? 'Попробуйте ещё раз, правильно приложив карту'
            : 'Попробуйте ещё раз, задержав дыхание и правильно приложив палец';
        if (scanModalPrimaryBtn) {
            scanModalPrimaryBtn.textContent = 'Повторить';
            scanModalPrimaryBtn.disabled = false;
        }
        if (scanModalSecondaryBtn) scanModalSecondaryBtn.disabled = false;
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

scanModeTabs.forEach(tab => {
    tab.addEventListener('click', function() {
        state.activeScanMode = this.dataset.scanMode || 'fingerprints';
        updateScanModalForMode(state.activeScanMode);
    });
});

if (scanModalPrimaryBtn) {
    scanModalPrimaryBtn.addEventListener('click', async function() {
        if (scanModal && scanModal.hidden) return;
        const actionText = scanModalPrimaryBtn.textContent;
        if (actionText === 'Сохранить' || actionText === 'Продолжить') {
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
    btnDeleteUnused.addEventListener('click', async function() {
        if (!confirm('Удалить всех неиспользуемых пользователей с устройства?')) return;
        try {
            showToast('Удаление неиспользуемых пользователей', 'info');
            const deleteResp = await fetch(API_BASE + '/enroll/deleteUnused', { method: 'DELETE' });
            if (!deleteResp.ok) {
                const err = await deleteResp.json().catch(() => ({}));
                throw new Error(err.message || err.error || 'Ошибка удаления');
            }
            const data = await deleteResp.json();
            const msg = data.message || 'Готово';
            showToast(msg, 'success');
        } catch (e) {
            console.error('deleteUnused error:', e);
            showToast('Ошибка: ' + e.message, 'error');
        }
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
        const userId = parseInt(userIdParam, 10);
        if (!isNaN(userId) && state.allUsers.some(u => u.id === userId)) {
            selectUser(userId);
        }
    }

    setInterval(checkPing, 30000);
}

init().catch(console.error);