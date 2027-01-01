let isConnected = false;
let connectedSsid = "";
let selectedSsid = "";
let scannedNetworks = [];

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
            data && data.ap_enabled ? "Точка доступу активна" : "Точка доступу вимкнена";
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
        button.disabled = false;
        updateActionButtonLabel();
    }
}

async function connectWifi() {
    const ssid = getCurrentSsid();
    const password = document.getElementById("wifi-pass").value;
    const authMode = document.getElementById("wifi-auth").value;

    if (!ssid) {
        alert("Оберіть або введіть назву Wi-Fi мережі");
        return;
    }

    try {
        const response = await fetch("/api/wifi/connect", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ ssid, password, auth_mode: authMode })
        });
        renderWifiStatus(await response.json());
    } catch (error) {
        console.log("Помилка запиту підключення");
    }
}

async function disconnectWifi() {
    try {
        await fetch("/api/wifi/disconnect", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({})
        });
        await refreshWifiStatus();
    } catch (error) {
        console.log("Помилка відключення Wi-Fi");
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
