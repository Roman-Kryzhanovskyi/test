let isConnected = false;
let connectedSsid = "";
let selectedSsid = "";
let scannedNetworks = [];
let isRestarting = false;

function getCurrentSsid() {
    const select = document.getElementById("wifi-ssid-select");
    if (select.value === "__manual__") {
        return document.getElementById("wifi-ssid-manual").value.trim();
    }
    return select.value.trim();
}

function updateActionButtonLabel() {
    const button = document.getElementById("btn-action");
    const currentSsid = getCurrentSsid();

    if (isConnected && (currentSsid === "" || currentSsid === connectedSsid)) {
        button.textContent = "Відключитись";
        button.classList.remove("wifi-btn-primary");
        button.classList.add("wifi-btn-danger");
    } else {
        button.textContent = "Підключитись";
        button.classList.remove("wifi-btn-danger");
        button.classList.add("wifi-btn-primary");
    }
}

function renderWifiStatus(data) {
    const apOnly = !!(data && data.ap_enabled && !data.connected);
    const scanButton = document.getElementById("btn-scan");
    const scanHint = document.getElementById("scan-hint");
    const ssidSelect = document.getElementById("wifi-ssid-select");
    const manualField = document.getElementById("manual-ssid-field");

    if (scanButton) scanButton.disabled = false;
    if (scanHint) {
        scanHint.textContent = apOnly
            ? "Точка доступу залишається активною під час сканування та перевірки нової мережі."
            : "Натисніть для пошуку доступних мереж";
    }
    if (ssidSelect && ![...ssidSelect.options].some(option => option.value === "__manual__")) {
        const option = document.createElement("option");
        option.value = "__manual__";
        option.textContent = "Ввести назву мережі вручну";
        ssidSelect.appendChild(option);
    }

    if (ssidSelect) {
        ssidSelect.disabled = false;
        if (ssidSelect.value !== "__manual__") {
            manualField.classList.add("wifi-hidden");
        }
    }

    if (data && Number.isInteger(data.max_retries)) {
        document.getElementById("wifi-max-retries").value = data.max_retries;
    }
    if (data && Number.isInteger(data.retry_delay_ms)) {
        document.getElementById("wifi-retry-delay").value = data.retry_delay_ms;
    }

    const topStatus = document.getElementById("network-top-status");
    if (topStatus) {
        const active = !!(data && (data.connected || data.ap_enabled));
        topStatus.lastChild.textContent = data && data.connected
            ? "Мережа"
            : (data && data.ap_enabled ? "Точка доступу" : "");
        const dot = topStatus.querySelector(".dot");
        if (dot) dot.style.display = active ? "" : "none";
        topStatus.style.opacity = active ? "1" : "0.45";
    }

    const box = document.getElementById("wifi-status");
    const textElement = document.getElementById("status-text");
    const detailsElement = document.getElementById("status-details");

    if (data && data.connected) {
        isConnected = true;
        connectedSsid = data.ssid || "";
        box.classList.add("connected");
        textElement.textContent = `Підключено до мережі: ${connectedSsid}`;
        detailsElement.textContent =
            `IP: ${data.ip || "-"} • Сигнал: ${data.rssi ?? "-"} dBm • Точка доступу: ${data.ap_enabled ? "увімкнена" : "вимкнена"}`;
    } else {
        isConnected = false;
        connectedSsid = "";
        box.classList.remove("connected");
        textElement.textContent = "Не підключено до мережі";
        detailsElement.textContent =
            data && data.ap_enabled
                ? "Точка доступу активна: " + (data.ap_ssid || "Plotter_Setup") + ". Проскануйте доступні мережі або введіть SSID вручну."
                : "Точка доступу вимкнена";
    }

    updateActionButtonLabel();
}

async function refreshWifiStatus() {
    try {
        renderWifiStatus(await fetchWifiStatus());
    } catch (error) {
        console.log("Не вдалося отримати стан мережі");
    }
}

function onNetworkSelect() {
    const select = document.getElementById("wifi-ssid-select");
    const manualField = document.getElementById("manual-ssid-field");
    const manualInput = document.getElementById("wifi-ssid-manual");
    const authSelect = document.getElementById("wifi-auth");

    if (select.value === "__manual__") {
        manualField.classList.remove("wifi-hidden");
        manualInput.focus();
        selectedSsid = manualInput.value.trim();
    } else {
        manualField.classList.add("wifi-hidden");
        selectedSsid = select.value;

        const network = scannedNetworks.find(item => item.ssid === selectedSsid);
        if (network) {
            authSelect.value = network.auth ? "WPA2" : "OPEN";
        }
    }

    updateActionButtonLabel();
}

function fillNetworkList(networks) {
    const select = document.getElementById("wifi-ssid-select");
    const previousSsid = getCurrentSsid();
    select.innerHTML = "";

    const placeholder = document.createElement("option");
    placeholder.value = "";
    placeholder.textContent = "Оберіть Wi-Fi мережу...";
    select.appendChild(placeholder);

    networks.forEach(network => {
        const option = document.createElement("option");
        option.value = network.ssid || "";
        option.textContent =
            `${network.ssid || "(прихована мережа)"} — ${network.rssi} dBm${network.auth ? " • 🔒" : " • відкрита"}`;
        select.appendChild(option);
    });

    const manualOption = document.createElement("option");
    manualOption.value = "__manual__";
    manualOption.textContent = "Інша мережа (ввести вручну)";
    select.appendChild(manualOption);

    if (previousSsid) {
        if (networks.some(network => network.ssid === previousSsid)) {
            select.value = previousSsid;
        } else {
            select.value = "__manual__";
            document.getElementById("manual-ssid-field").classList.remove("wifi-hidden");
            document.getElementById("wifi-ssid-manual").value = previousSsid;
        }
    }
}

async function scanNetworks() {
    const button = document.getElementById("btn-scan");
    const hint = document.getElementById("scan-hint");
    button.disabled = true;
    hint.textContent = "Сканування...";

    try {
        const response = await fetch("/api/wifi/scan");
        if (!response.ok) {
            throw new Error("Помилка HTTP: " + response.status);
        }

        const networks = await response.json();
        scannedNetworks = Array.isArray(networks) ? networks : [];
        fillNetworkList(scannedNetworks);
        hint.textContent = `Знайдено мереж: ${scannedNetworks.length}`;
    } catch (error) {
        hint.textContent = "Помилка під час сканування";
    } finally {
        button.disabled = false;
        updateActionButtonLabel();
    }
}

async function handleActionButton() {
    const button = document.getElementById("btn-action");
    const currentSsid = getCurrentSsid();
    button.disabled = true;

    try {
        if (isConnected && (currentSsid === "" || currentSsid === connectedSsid)) {
            await disconnectWifi();
        } else {
            await connectWifi();
        }
    } finally {
        if (!isRestarting) {
            button.disabled = false;
            updateActionButtonLabel();
        }
    }
}

async function connectWifi() {
    const ssid = getCurrentSsid();
    const password = document.getElementById("wifi-pass").value;
    const authMode = document.getElementById("wifi-auth").value;
    const maxRetries = Number(document.getElementById("wifi-max-retries").value);
    const retryDelayMs = Number(document.getElementById("wifi-retry-delay").value);

    if (!Number.isInteger(maxRetries) || maxRetries < 5 || maxRetries > 10 ||
        !Number.isInteger(retryDelayMs) || retryDelayMs < 1000 ||
        retryDelayMs > 5000 || retryDelayMs % 500 !== 0) {
        alert("Кількість спроб: 5–10. Інтервал: 1000–5000 мс із кроком 500 мс.");
        return;
    }

    if (!ssid) {
        alert("Оберіть або введіть назву Wi-Fi мережі");
        return;
    }

    const button = document.getElementById("btn-action");
    const statusText = document.getElementById("status-text");
    const details = document.getElementById("status-details");
    button.disabled = true;
    statusText.textContent = "Зберігаю параметри мережі...";
    details.textContent = "Після збереження ESP32 перезавантажиться та перевірить підключення.";

    try {
        const response = await fetch("/api/wifi/connect", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({
                ssid,
                password,
                auth_mode: authMode,
                max_retries: maxRetries,
                retry_delay_ms: retryDelayMs
            })
        });
        const result = await response.json();
        if (!response.ok || !result.ok) {
            throw new Error(result.error || "Не вдалося зберегти параметри");
        }

        isRestarting = true;
        statusText.textContent = "Перевіряю підключення до нової мережі...";
        details.textContent = "ESP32 тимчасово працюватиме в AP+STA. Якщо підключення успішне, параметри буде збережено та пристрій перезапуститься в STA. Якщо ні — точка доступу залишиться доступною.";
        document.getElementById("wifi-status").classList.remove("connected");
        startDeviceReconnectMonitor();
    } catch (error) {
        statusText.textContent = "Не вдалося зберегти параметри мережі";
        details.textContent = error.message || "Перевірте з'єднання та повторіть спробу.";
        button.disabled = false;
    }
}

function startDeviceReconnectMonitor() {
    const button = document.getElementById("btn-action");
    const statusText = document.getElementById("status-text");
    const details = document.getElementById("status-details");
    const candidates = [
        "http://plotter.local/",
        window.location.origin + "/"
    ];
    const uniqueCandidates = [...new Set(candidates)];
    const startedAt = Date.now();

    button.disabled = true;

    async function probe(url) {
        try {
            await fetch(url + (url.includes("?") ? "&" : "?") + "probe=" + Date.now(), {
                mode: "no-cors",
                cache: "no-store"
            });
            return true;
        } catch (_) {
            return false;
        }
    }

    async function retry() {
        for (const url of uniqueCandidates) {
            if (await probe(url)) {
                statusText.textContent = "Пристрій знову доступний";
                details.textContent = "Відкриваю вебінтерфейс...";
                window.location.replace(url);
                return;
            }
        }

        if (Date.now() - startedAt < 90000) {
            setTimeout(retry, 2500);
        } else {
            statusText.textContent = "Очікування завершено";
            details.textContent = "Якщо ESP32 підключився до нової мережі, підключіть комп’ютер або телефон до неї та відкрийте http://plotter.local або IP пристрою зі списку DHCP роутера. Якщо перевірка не вдалася, точка доступу Plotter_Setup має залишитися доступною за адресою 192.168.4.1.";
            /* Keep controls locked until the user reconnects and reloads the page. */
        }
    }

    setTimeout(retry, 7000);
}

async function disconnectWifi() {
    const statusText = document.getElementById("status-text");
    const details = document.getElementById("status-details");
    try {
        const response = await fetch("/api/wifi/disconnect", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({})
        });
        const result = await response.json();
        if (!response.ok || !result.ok) {
            throw new Error(result.error || "Не вдалося перейти в режим точки доступу");
        }
        isRestarting = true;
        statusText.textContent = "Пристрій перезапускається в режимі точки доступу...";
        details.textContent = "Після перезапуску підключіться до Wi-Fi Plotter_Setup. Сторінка спробує відкритися автоматично, якщо пристрій знову стане доступним.";
        startDeviceReconnectMonitor();
    } catch (error) {
        statusText.textContent = "Не вдалося перейти в режим точки доступу";
        details.textContent = error.message || "Перевірте з'єднання та повторіть спробу.";
    }
}

document.getElementById("wifi-ssid-manual").addEventListener("input", () => {
    selectedSsid = getCurrentSsid();
    updateActionButtonLabel();
});

window.scanNetworks = scanNetworks;
window.onNetworkSelect = onNetworkSelect;
window.handleActionButton = handleActionButton;
refreshWifiStatus();
