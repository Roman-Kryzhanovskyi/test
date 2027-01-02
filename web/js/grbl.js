
/* grbl.js - GRBL Web interface */

(() => {
    "use strict";

    const API = "/api/grbl";

    /* ---------------------------------------------------------
     * DOM
     * --------------------------------------------------------- */

    const statusDot = document.getElementById("grbl-status-dot");
    const statusText = document.getElementById("grbl-status-text");

    const baudrateInput = document.getElementById("grbl-baudrate");
    const discardResponsesInput =document.getElementById("grbl-discard-responses");

    const connectButton = document.getElementById("btn-grbl-connect");
    const disconnectButton = document.getElementById("btn-grbl-disconnect");
    const applySpeedButton = document.getElementById("btn-grbl-apply-speed");

    const controllerButton = document.getElementById("btn-grbl-read-controller");

    const readBank1Button = document.getElementById("btn-grbl-read-bank1");
    const readBank2Button = document.getElementById("btn-grbl-read-bank2");
    const saveBank1Button = document.getElementById("btn-grbl-save-bank1");
    const saveBank2Button = document.getElementById("btn-grbl-save-bank2");
    const defaultsButton = document.getElementById("btn-grbl-defaults");
    const saveButton = document.getElementById("btn-grbl-save");

    const firmwareOutput = document.getElementById("grbl-firmware");
    const settingsBody = document.getElementById("grbl-settings-body");

    /* ---------------------------------------------------------
     * State
     * --------------------------------------------------------- */

    let connected = false;
    let busy = false;
    let sessionId = null;
    let heartbeatTimer = null;
    let connectionStatusText = "Відключено";

    /* ---------------------------------------------------------
     * GRBL setting descriptions
     * --------------------------------------------------------- */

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

    /* ---------------------------------------------------------
     * UI state
     * --------------------------------------------------------- */

    function setStatus(isConnected, text) {
        connected = isConnected;
        connectionStatusText = text;

        if (statusDot) {
            statusDot.style.background =
                isConnected ? "#16a34a" : "#e6a23c";
        }

        if (statusText) {
            statusText.textContent = text;
        }

        // Clear controller data whenever the WEB session becomes disconnected.
        if (!isConnected) {
            clearSettings();
            if (firmwareOutput) {
                firmwareOutput.textContent = "";
            }
        }

        updateControls();
    }

    function updateControls() {
        if (connectButton) {
            connectButton.disabled = connected || busy;
        }

        if (disconnectButton) {
            disconnectButton.disabled = !connected || busy;
        }

        if (applySpeedButton) {
            applySpeedButton.disabled = !connected || busy;
        }

        if (discardResponsesInput) {
            discardResponsesInput.disabled = !connected || busy;
        }

        if (controllerButton) {
            controllerButton.disabled = !connected || busy;
        }

        if (baudrateInput) {
            baudrateInput.disabled = !connected || busy;
        }

        if (readBank1Button) readBank1Button.disabled = busy;
        if (readBank2Button) readBank2Button.disabled = busy;
        if (saveBank1Button) saveBank1Button.disabled = busy || !hasSettings();
        if (saveBank2Button) saveBank2Button.disabled = busy || !hasSettings();
        if (defaultsButton) defaultsButton.disabled = busy;
        if (saveButton) saveButton.disabled = busy || !connected || !hasSettings();
    }

    function setBusy(value) {
        busy = value;

        if (statusText && connected) {
            statusText.textContent = value
                ? "Обмін з контролером..."
                : connectionStatusText;
        }

        updateControls();
    }

    /* ---------------------------------------------------------
     * HTTP API
     * --------------------------------------------------------- */

    async function post(path, data = {}) {
        const response = await fetch(`${API}/${path}`, {
            method: "POST",
            headers: {
                "Content-Type": "application/json"
            },
            body: JSON.stringify(data)
        });

        let result;

        try {
            result = await response.json();
        } catch {
            throw new Error(`Некоректна відповідь сервера: HTTP ${response.status}`);
        }

        if (!response.ok) {
            throw new Error(result.status || `HTTP ${response.status}`);
        }

        return result;
    }

    async function get(path) {
        const response = await fetch(`${API}/${path}`);

        let result;

        try {
            result = await response.json();
        } catch {
            throw new Error(`Некоректна відповідь сервера: HTTP ${response.status}`);
        }

        if (!response.ok) {
            throw new Error(result.status || `HTTP ${response.status}`);
        }

        return result;
    }

    async function loadBaudrate() {
        if (!baudrateInput) {
            return;
        }

        try {
            const result = await get("speed");
            const baudrate = Number(result.baudrate);

            if (!Number.isInteger(baudrate) || baudrate < 9600 || baudrate > 250000) {
                throw new Error("Некоректна швидкість UART");
            }

            const exists = Array.from(baudrateInput.options)
                .some(option => Number(option.value) === baudrate);

            // Якщо швидкість нестандартна — додаємо її до списку.
            if (!exists) {
                const option = document.createElement("option");
                option.value = String(baudrate);
                option.textContent = `${baudrate} (збережена)`;
                baudrateInput.appendChild(option);
            }

            baudrateInput.value = String(baudrate);

        } catch (error) {
            console.error("GRBL baudrate:", error);
            alert(`Не вдалося прочитати швидкість UART:\n${error.message}`);
        }
    }

    async function loadOptions() {
        if (!discardResponsesInput) {
            return;
        }

        try {
            const result = await get("options");

            if (typeof result.discard_responses !== "boolean") {
                throw new Error("Некоректне значення discard_responses");
            }

            discardResponsesInput.checked = result.discard_responses;

        } catch (error) {
            console.error("GRBL options:", error);
            alert(`Не вдалося прочитати налаштування:\n${error.message}`);
        }
    }

    async function saveOptions() {
        if (!discardResponsesInput) {
            return;
        }

        const value = discardResponsesInput.checked;

        try {
            if (!connected || sessionId === null) {
                throw new Error("Спочатку підключіться до GRBL");
            }

            const result = await post("options", {
                discard_responses: value,
                session: sessionId
            });

            if (result.status !== "ok" ||
                result.discard_responses !== value) {
                throw new Error(result.status || "Помилка збереження");
            }

        } catch (error) {
            console.error("GRBL options:", error);

            // Повертаємо попереднє значення з сервера.
            discardResponsesInput.checked = !value;

            alert(`Не вдалося зберегти налаштування:\n${error.message}`);
        }
    }

    async function applySpeed() {
        if (busy || !connected || sessionId === null || !baudrateInput) return;

        const baudrate = Number(baudrateInput.value);
        if (!Number.isInteger(baudrate) || baudrate < 9600 || baudrate > 250000) {
            alert("Некоректна швидкість UART");
            return;
        }

        setBusy(true);
        try {
            const result = await post("speed", { baudrate, session: sessionId });
            if (result.status !== "ok" || Number(result.baudrate) !== baudrate) {
                throw new Error(result.status || "Помилка застосування швидкості");
            }

            if (!result.initialized) {
                setStatus(true, "Підключено — немає відповіді");
                alert(
                    "Швидкість UART змінено, але контролер не підтвердив Reset/$X. " +
                    "Перевірте вибрану швидкість і з'єднання."
                );
                return;
            }

            setStatus(true, "Підключено");
            if (firmwareOutput) firmwareOutput.textContent = "";
            await sendCommand("$I");
            alert("Швидкість UART застосовано, GRBL перезапущено та розблоковано: " + baudrate + " baud");
        } catch (error) {
            console.error("GRBL speed:", error);
            alert("Не вдалося застосувати швидкість UART:\n" + error.message);
        } finally {
            setBusy(false);
        }
    }
    /* ---------------------------------------------------------
     * GRBL response processing
     * --------------------------------------------------------- */

    // Values are fetched from the firmware's GRBL_DEFAULT_* macros.
    let defaultSettings = {};

    function hasSettings() {
        return !!settingsBody && settingsBody.querySelectorAll("tr[data-setting-id]").length > 0;
    }

    function clearSettings() {
        if (!settingsBody) return;

        settingsBody.innerHTML = `
            <tr>
                <td colspan="4" style="text-align:center;color:#8491a3">
                    Спочатку прочитайте параметри контролера
                </td>
            </tr>
        `;
    }

    function addSetting(id, value) {
        if (!settingsBody) {
            return;
        }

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
            defaultCell.textContent = Object.prototype.hasOwnProperty.call(defaultSettings, id)
                ? String(defaultSettings[id])
                : "—";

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

        if (!text) {
            return;
        }

        console.log("GRBL:", text);

        /*
         * Controller setting:
         * $100=250.000
         */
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

        /*
         * Firmware information.
         */
        if (text.startsWith("[VER:") ||
            text.startsWith("[OPT:")) {

            if (firmwareOutput) {
                if (
                    firmwareOutput.textContent.startsWith("Немає даних") ||
                    firmwareOutput.textContent.startsWith("Помилка")
                ) {
                    firmwareOutput.textContent = "";
                }

                firmwareOutput.textContent += text + "\n";
            }

            return;
        }

        /*
         * GRBL errors and alarms.
         */
        if (text.startsWith("ALARM:") ||
            text.startsWith("error:")) {

            console.warn("GRBL повідомлення:", text);
        }
    }

    function processResponse(result) {
        if (!result || !Array.isArray(result.lines)) {
            throw new Error("Відповідь GRBL не містить масиву lines");
        }

        result.lines.forEach(processLine);

        if (result.status !== "ok") {
            const details = result.lines.join("\n");

            throw new Error(
                details
                    ? `${result.status}\n${details}`
                    : result.status
            );
        }

        return result.lines;
    }

    /* ---------------------------------------------------------
     * Send one command and wait for its complete response
     * --------------------------------------------------------- */

    async function sendCommand(command) {
        if (!connected) {
            throw new Error("Контролер не підключений");
        }

        if (sessionId === null) throw new Error("Немає активної сесії GRBL");

        const result = await post("send", { command, session: sessionId });

        return processResponse(result);
    }

    /* ---------------------------------------------------------
     * Connect
     * --------------------------------------------------------- */

    async function connect() {
        if (busy || connected) return;

        setStatus(false, "Підключення...");
        setBusy(true);

        try {
            const result = await post("connect");

            if (result.status !== "connected" ||
                !Number.isInteger(Number(result.session)) ||
                Number(result.session) <= 0) {
                throw new Error(result.status || "Помилка підключення");
            }

            sessionId = Number(result.session);
            setStatus(true, "Підключено");
            startHeartbeat();
            clearSettings();

            if (firmwareOutput) {
                firmwareOutput.textContent = "";
            }

            /*
             * The server has already sent Ctrl-X, waited for startup,
             * and attempted $X. Query firmware only after successful unlock.
             * Keep the session on failure so the baudrate can be corrected.
             */
            if (result.initialized) {
                await sendCommand("$I");
            } else {
                setStatus(true, "Підключено — немає відповіді");
                alert(
                    "Менеджер GRBL підключено, але контролер не підтвердив Reset/$X. " +
                    "Перевірте швидкість UART і натисніть «Застосувати швидкість»."
                );
            }

        } catch (error) {
            console.error("GRBL connect:", error);

            if (sessionId !== null) {
                try {
                    await post("disconnect", { session: sessionId });
                } catch (disconnectError) {
                    console.error("GRBL disconnect after connect error:", disconnectError);
                }
            }

            stopHeartbeat();
            sessionId = null;
            setStatus(false, "Помилка підключення");
            alert("Не вдалося отримати доступ до GRBL:\n" + error.message);

        } finally {
            setBusy(false);
        }
    }

    function startHeartbeat() {
        stopHeartbeat();
        heartbeatTimer = window.setInterval(async () => {
            if (sessionId === null) return;
            try { await post("heartbeat", { session: sessionId }); }
            catch (error) {
                console.warn("GRBL session heartbeat:", error);
                stopHeartbeat();
                sessionId = null;
                clearSettings();
                if (firmwareOutput) {
                    firmwareOutput.textContent = "Немає даних. Сесію втрачено через таймаут. Підключіться до контролера повторно.";
                }
                setStatus(false, "Сесію втрачено");
            }
        }, 5000);
    }

    function stopHeartbeat() {
        if (heartbeatTimer !== null) {
            window.clearInterval(heartbeatTimer);
            heartbeatTimer = null;
        }
    }
    /* ---------------------------------------------------------
     * Disconnect
     * --------------------------------------------------------- */

    async function disconnect() {
        if (busy || !connected || sessionId === null) return;
        setBusy(true);
        try {
            const result = await post("disconnect", { session: sessionId });
            if (result.status !== "disconnected") throw new Error(result.status || "Помилка відключення");
            stopHeartbeat();
            sessionId = null;
            clearSettings();
            if (firmwareOutput) firmwareOutput.textContent = "Немає даних. Підключіться до контролера та прочитайте інформацію.";
            await loadBaudrate();
            setStatus(false, "Відключено");
        } catch (error) {
            console.error("GRBL disconnect:", error);
            alert("Помилка відключення:\n" + error.message);
        } finally {
            setBusy(false);
        }
    }
    /* ---------------------------------------------------------
     * Read firmware
     * --------------------------------------------------------- */

    async function readFirmware() {
        if (busy || !connected) {
            return;
        }

        setBusy(true);

        try {
            if (firmwareOutput) {
                firmwareOutput.textContent = "";
            }

            await sendCommand("$I");

        } catch (error) {
            console.error("GRBL firmware:", error);
            alert(`Помилка читання інформації:\n${error.message}`);

        } finally {
            setBusy(false);
        }
    }

    /* ---------------------------------------------------------
     * Read controller settings
     * --------------------------------------------------------- */

    async function readController() {
        if (busy || !connected) {
            return;
        }

        setBusy(true);

        try {
            clearSettings();

            await sendCommand("$$");

        } catch (error) {
            console.error("GRBL settings:", error);
            alert(`Помилка читання параметрів:\n${error.message}`);

        } finally {
            setBusy(false);
        }
    }

    /* ---------------------------------------------------------
     * Archive, defaults and writing settings
     * --------------------------------------------------------- */

    async function saveArchive(bank) {
        if (busy || !hasSettings()) return;
        const settings = Array.from(settingsBody.querySelectorAll("tr[data-setting-id]"))
            .map(row => ({ id: Number(row.dataset.settingId), value: Number(row.querySelector("input").value) }));
        if (settings.some(item => !Number.isFinite(item.value))) {
            alert("Перевірте значення параметрів у таблиці.");
            return;
        }
        if (!confirm("Зберегти поточні значення таблиці в банк " + bank + "?")) return;
        setBusy(true);
        try {
            const result = await post("archive", { bank, settings });
            if (result.status !== "ok") throw new Error(result.status || "Помилка збереження");
            alert("Налаштування збережено в банк " + bank + " ESP32.");
        } catch (error) {
            alert("Не вдалося зберегти банк " + bank + ":\n" + error.message);
        } finally {
            setBusy(false);
        }
    }

    async function readArchive(bank) {
        if (busy) return;
        setBusy(true);
        try {
            const result = await get("archive?bank=" + bank);
            if (!Array.isArray(result.settings) || result.settings.length === 0)
                throw new Error("Банк " + bank + " порожній");
            clearSettings();
            result.settings.forEach(item => {
                if (!Number.isInteger(Number(item.id)) || !Number.isFinite(Number(item.value)))
                    throw new Error("Банк містить некоректні дані");
                addSetting(Number(item.id), String(item.value));
            });
        } catch (error) {
            alert("Не вдалося завантажити банк " + bank + ":\n" + error.message);
        } finally {
            setBusy(false);
        }
    }

    async function loadDefaults() {
        if (busy) return;
        setBusy(true);
        try {
            const result = await get("defaults");
            if (!Array.isArray(result.settings) || result.settings.length === 0) {
                throw new Error("Прошивка не повернула початкові параметри");
            }

            defaultSettings = {};
            result.settings.forEach(item => {
                const id = Number(item.id);
                const value = Number(item.value);
                if (!Number.isInteger(id) || !Number.isFinite(value)) {
                    throw new Error("Некоректне початкове значення параметра");
                }
                defaultSettings[id] = value;
            });

            clearSettings();
            result.settings.forEach(item => addSetting(Number(item.id), String(item.value)));
        } catch (error) {
            console.error("GRBL defaults:", error);
            alert("Не вдалося завантажити дефолтні значення з прошивки:\n" + error.message);
        } finally {
            setBusy(false);
        }
    }

    async function loadDefaultReferenceValues() {
        try {
            const result = await get("defaults");
            if (!Array.isArray(result.settings)) throw new Error("Некоректна відповідь defaults");
            defaultSettings = {};
            result.settings.forEach(item => {
                const id = Number(item.id);
                const value = Number(item.value);
                if (Number.isInteger(id) && Number.isFinite(value)) defaultSettings[id] = value;
            });

            // Refresh the default-value column if controller settings are already displayed.
            settingsBody?.querySelectorAll("tr[data-setting-id]").forEach(row => {
                const id = Number(row.dataset.settingId);
                const cell = row.children[2];
                if (cell) cell.textContent = Object.prototype.hasOwnProperty.call(defaultSettings, id)
                    ? String(defaultSettings[id]) : "—";
            });
        } catch (error) {
            console.error("GRBL defaults:", error);
        }
    }

    async function saveControllerSettings() {
        if (busy || !connected || !hasSettings()) return;
        const settings = Array.from(settingsBody.querySelectorAll("tr[data-setting-id]"))
            .map(row => ({ id: Number(row.dataset.settingId), value: row.querySelector("input").value.trim() }));
        if (settings.some(item => item.value === "" || !Number.isFinite(Number(item.value)))) {
            alert("Перевірте значення параметрів у таблиці.");
            return;
        }
        if (!confirm("Записати всі значення з таблиці в контролер GRBL?")) return;
        setBusy(true);
        try {
            for (const item of settings) await sendCommand("$" + item.id + "=" + item.value);
            alert("Параметри успішно записані в контролер.");
        } catch (error) {
            alert("Помилка запису параметрів:\n" + error.message);
        } finally {
            setBusy(false);
        }
    }

    /* ---------------------------------------------------------
     * Event handlers
     * --------------------------------------------------------- */

    discardResponsesInput?.addEventListener("change", saveOptions);

    connectButton?.addEventListener("click", connect);

    applySpeedButton?.addEventListener("click", applySpeed);

    disconnectButton?.addEventListener("click", disconnect);

    function releaseSessionOnPageExit() {
        if (sessionId === null) return;

        const payload = JSON.stringify({ session: sessionId });

        fetch(API + "/disconnect", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: payload,
            keepalive: true
        }).catch(error => {
            console.warn("GRBL session release:", error);
        });

        stopHeartbeat();
        sessionId = null;
        setStatus(false, "Відключено");
    }

    /*
     * Release the exclusive GRBL resource when this page is hidden
     * or navigated away. The server watchdog remains the fallback.
     */
    document.addEventListener("visibilitychange", () => {
        if (document.visibilityState === "hidden") {
            releaseSessionOnPageExit();
        }
    });

    window.addEventListener("pagehide", releaseSessionOnPageExit);

    controllerButton?.addEventListener("click", readController);
    readBank1Button?.addEventListener("click", () => readArchive(1));
    readBank2Button?.addEventListener("click", () => readArchive(2));
    saveBank1Button?.addEventListener("click", () => saveArchive(1));
    saveBank2Button?.addEventListener("click", () => saveArchive(2));
    defaultsButton?.addEventListener("click", loadDefaults);
    saveButton?.addEventListener("click", saveControllerSettings);

    /* ---------------------------------------------------------
     * Initial state
     * --------------------------------------------------------- */

    loadBaudrate();
    loadOptions();
    loadDefaultReferenceValues();
    setStatus(false, "Відключено");
})();
