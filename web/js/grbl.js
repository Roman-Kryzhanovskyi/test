
/* grbl.js - GRBL Web interface */

(() => {
    "use strict";

    const API = "/api/grbl";

    const statusDot = document.getElementById("grbl-status-dot");
    const statusText = document.getElementById("grbl-status-text");

    const connectButton = document.getElementById("btn-grbl-connect");
    const disconnectButton = document.getElementById("btn-grbl-disconnect");

    const firmwareButton = document.getElementById("btn-grbl-read-firmware");
    const controllerButton = document.getElementById("btn-grbl-read-controller");

    const firmwareOutput = document.getElementById("grbl-firmware");
    const settingsBody = document.getElementById("grbl-settings-body");

    let connected = false;
    let polling = false;
    let pollTimer = null;

    const descriptions = {
        0: "Кроки на міліметр по осі X",
        1: "Кроки на міліметр по осі Y",
        2: "Кроки на міліметр по осі Z",
        3: "Імпульс керування кроковим двигуном",
        4: "Інверсія сигналу крокового імпульсу",
        5: "Інверсія сигналу кінцевих вимикачів",
        6: "Інверсія сигналу Probe",
        10: "Маска звітування статусу",
        11: "Відхилення траєкторії (junction deviation)",
        12: "Допуск дуги",
        13: "Формат звіту координат",
        20: "М'які обмеження",
        21: "Жорсткі обмеження",
        22: "Homing cycle",
        23: "Інверсія напрямку пошуку Home",
        24: "Швидкість пошуку Home",
        25: "Швидкість підходу Home",
        26: "Затримка перемикання вимикачів",
        27: "Відступ після Home",
        30: "Максимальна швидкість шпинделя",
        31: "Мінімальна швидкість шпинделя",
        32: "Режим лазера",
        100: "Кроки на міліметр по осі X",
        101: "Кроки на міліметр по осі Y",
        102: "Кроки на міліметр по осі Z",
        110: "Максимальна швидкість осі X",
        111: "Максимальна швидкість осі Y",
        112: "Максимальна швидкість осі Z",
        120: "Прискорення осі X",
        121: "Прискорення осі Y",
        122: "Прискорення осі Z",
        130: "Максимальний хід осі X",
        131: "Максимальний хід осі Y",
        132: "Максимальний хід осі Z"
    };

    function setStatus(isConnected, text) {
        connected = isConnected;

        if (statusDot) {
            statusDot.style.background =
                isConnected ? "#16a34a" : "#e6a23c";
        }

        if (statusText) {
            statusText.textContent = text;
        }

        if (connectButton) {
            connectButton.disabled = isConnected;
        }

        if (disconnectButton) {
            disconnectButton.disabled = !isConnected;
        }
    }

    async function post(path, data = {}) {
        const response = await fetch(`${API}/${path}`, {
            method: "POST",
            headers: {
                "Content-Type": "application/json"
            },
            body: JSON.stringify(data)
        });

        const result = await response.json();

        if (!response.ok) {
            throw new Error(result.status || `HTTP ${response.status}`);
        }

        return result;
    }

    async function sendCommand(command) {
        if (!connected) {
            throw new Error("Контролер не підключений");
        }

        return post("send", { command });
    }

    function addSetting(id, value) {
        if (!settingsBody) return;

        let row = settingsBody.querySelector(
            `tr[data-setting-id="${id}"]`
        );

        if (!row) {
            row = document.createElement("tr");
            row.dataset.settingId = id;

            const idCell = document.createElement("td");
            idCell.textContent = `$${id}`;

            const valueCell = document.createElement("td");
            const input = document.createElement("input");

            input.type = "number";
            input.step = "any";
            input.className = "grbl-setting-value";
            input.dataset.settingId = id;

            valueCell.appendChild(input);

            const defaultCell = document.createElement("td");
            defaultCell.textContent = "—";

            const descriptionCell = document.createElement("td");
            descriptionCell.textContent =
                descriptions[id] || "Параметр GRBL";

            row.append(
                idCell,
                valueCell,
                defaultCell,
                descriptionCell
            );

            settingsBody.appendChild(row);
        }

        const input = row.querySelector("input");
        input.value = value;
    }

    function processLine(line) {
        const text = String(line).trim();

        if (!text) return;

        console.log("GRBL:", text);

        const settingMatch = text.match(
            /^\$(\d+)=([-+]?(?:\d+\.?\d*|\.\d+))$/
        );

        if (settingMatch) {
            addSetting(
                Number(settingMatch[1]),
                settingMatch[2]
            );
            return;
        }

        if (text.startsWith("[VER:") ||
            text.startsWith("[OPT:")) {

            if (firmwareOutput) {
                firmwareOutput.textContent += text + "\n";
            }
        }

        if (text.startsWith("ALARM:") ||
            text.startsWith("error:")) {
            console.warn("GRBL повідомлення:", text);
        }
    }

    async function pollEvents() {
        if (!connected || polling) return;

        polling = true;

        try {
            const response = await fetch(`${API}/events`);
            const result = await response.json();

            if (!response.ok) {
                throw new Error(result.status || "Помилка читання подій");
            }

            if (Array.isArray(result.events)) {
                result.events.forEach(processLine);
            }
        } catch (error) {
            console.error("GRBL events:", error);
        } finally {
            polling = false;
        }
    }

    function startPolling() {
        stopPolling();

        pollTimer = setInterval(pollEvents, 200);
    }

    function stopPolling() {
        if (pollTimer !== null) {
            clearInterval(pollTimer);
            pollTimer = null;
        }
    }

    async function connect() {
        try {
            const result = await post("connect");

            if (result.status !== "connected") {
                throw new Error(result.status);
            }

            setStatus(true, "Підключено");
            startPolling();

            if (firmwareOutput) {
                firmwareOutput.textContent = "";
            }

            await sendCommand("$I");
            await sendCommand("$$");

        } catch (error) {
            console.error("GRBL connect:", error);
            setStatus(false, "Помилка підключення");
            stopPolling();
            alert(`Не вдалося підключитися до GRBL: ${error.message}`);
        }
    }

    async function disconnect() {
        try {
            stopPolling();

            await post("disconnect");

            setStatus(false, "Відключено");

        } catch (error) {
            console.error("GRBL disconnect:", error);
            alert(`Помилка відключення: ${error.message}`);
        }
    }

    async function readFirmware() {
        if (firmwareOutput) {
            firmwareOutput.textContent = "";
        }

        try {
            await sendCommand("$I");
        } catch (error) {
            alert(error.message);
        }
    }

    async function readController() {
        if (settingsBody) {
            settingsBody.innerHTML = "";
        }

        try {
            await sendCommand("$$");
        } catch (error) {
            alert(error.message);
        }
    }

    connectButton?.addEventListener("click", connect);
    disconnectButton?.addEventListener("click", disconnect);
    firmwareButton?.addEventListener("click", readFirmware);
    controllerButton?.addEventListener("click", readController);

    setStatus(false, "Відключено");
})();
