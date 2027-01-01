async function refreshIndexNetworkStatus() {
    try {
        const data = await fetchWifiStatus();
        const ipElement = document.getElementById("index-ip");
        const wifiElement = document.getElementById("index-wifi");

        const networkLabel = document.querySelector(".top-status .status:first-child");
        if (networkLabel) {
            const active = data.connected || data.ap_enabled;
            networkLabel.lastChild.textContent = data.connected
                ? "Мережа"
                : (data.ap_enabled ? "Точка доступу" : "");
            const dot = networkLabel.querySelector(".dot");
            if (dot) dot.style.display = active ? "" : "none";
            networkLabel.style.opacity = active ? "1" : "0.45";
        }

        if (ipElement) {
            ipElement.textContent = data.connected
                ? (data.ip || "—")
                : "Точка доступу: 192.168.4.1";
        }

        if (wifiElement) {
            wifiElement.textContent = data.connected
                ? `Підключено: ${data.ssid || "невідома мережа"}`
                : (data.ap_enabled
                    ? "Точка доступу: " + (data.ap_ssid || "активна")
                    : "Не підключено");
        }
    } catch (error) {
        console.log("Не вдалося отримати стан мережі");
    }
}

refreshIndexNetworkStatus();
setInterval(refreshIndexNetworkStatus, 5000);

let indexGrblStatusTimer = null;

async function refreshIndexGrblStatus() {
    const connectionElement = document.getElementById("index-grbl-connection");
    const versionElement = document.getElementById("index-grbl-version");
    const topElement = document.getElementById("index-grbl-top");
    const topDot = document.getElementById("index-grbl-top-dot");
    const ownerElement = document.getElementById("index-grbl-owner");

    try {
        const response = await fetch("/api/grbl/device-status", { cache: "no-store" });
        if (!response.ok) throw new Error("HTTP " + response.status);

        const data = await response.json();
        if (ownerElement) ownerElement.textContent = data.owner || (data.busy ? "Зайнятий" : "Вільний");

        const connected = data.connected === true;
        if (connectionElement) {
            connectionElement.textContent = connected ? "Підключено" : "Не підключено";
            connectionElement.style.background = connected ? "#e6f7ed" : "#fff4df";
            connectionElement.style.color = connected ? "#23834d" : "#c58b25";
        }

        if (versionElement) versionElement.textContent = connected && data.version ? data.version : "Немає даних";
        if (topElement) topElement.lastChild.textContent = "GRBL";
        if (topDot) topDot.style.background = connected ? "#36a269" : "#e6a23c";
    } catch (error) {
        if (connectionElement) connectionElement.textContent = "Помилка опитування";
        if (versionElement) versionElement.textContent = "Немає даних";
        if (topElement) topElement.lastChild.textContent = "GRBL";
        if (ownerElement) ownerElement.textContent = "Немає даних";
        if (topDot) topDot.style.background = "#e6a23c";
    }
}

refreshIndexGrblStatus();
indexGrblStatusTimer = setInterval(refreshIndexGrblStatus, 3000);

window.addEventListener("pagehide", () => {
    if (indexGrblStatusTimer !== null) {
        clearInterval(indexGrblStatusTimer);
        indexGrblStatusTimer = null;
    }
});

// Поки OTA не реалізовано, тут доступний лише вибір BIN-файлу.
const firmwareFileInput = document.getElementById("firmware-file");
const firmwareFileName = document.getElementById("firmware-file-name");
const firmwareStatus = document.getElementById("firmware-status");

if (firmwareFileInput) {
    firmwareFileInput.addEventListener("change", () => {
        const file = firmwareFileInput.files && firmwareFileInput.files[0];

        if (firmwareFileName) {
            firmwareFileName.textContent = file
                ? `${file.name} (${(file.size / 1024).toFixed(1)} КіБ)`
                : "Файл не вибрано";
        }

        if (firmwareStatus) {
            firmwareStatus.textContent = file
                ? "Файл вибрано. Завантаження стане доступним після реалізації OTA."
                : "Керування прошивкою буде активовано після реалізації OTA.";
        }
    });
}
