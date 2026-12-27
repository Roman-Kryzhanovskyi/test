async function fetchWifiStatus() {
    const response = await fetch("/api/wifi/status", { cache: "no-store" });
    if (!response.ok) {
        throw new Error("HTTP " + response.status);
    }
    return response.json();
}

window.fetchWifiStatus = fetchWifiStatus;