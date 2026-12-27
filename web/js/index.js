async function refreshIndexNetworkStatus() {
    try {
        const data = await fetchWifiStatus();
        const ipElement = document.getElementById("index-ip");
        const wifiElement = document.getElementById("index-wifi");

        if (ipElement) {
            ipElement.textContent = data.connected
                ? (data.ip || "—")
                : "Точка доступу: 192.168.4.1";
        }

        if (wifiElement) {
            wifiElement.textContent = data.connected
                ? `Підключено: ${data.ssid || "невідома мережа"}`
                : (data.ap_enabled ? "Тільки точка доступу" : "Не підключено");
        }
    } catch (error) {
        console.log("Не вдалося отримати стан мережі");
    }
}

refreshIndexNetworkStatus();
setInterval(refreshIndexNetworkStatus, 5000);
