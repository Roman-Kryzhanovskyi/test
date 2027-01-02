(() => {
    "use strict";

    const API = "/api/console";
    const connectButton = document.querySelector(".console-connect-btn");
    const stateBox = document.querySelector(".console-connection-state");
    const stateText = stateBox?.querySelector("span:last-child");
    const stateDot = stateBox?.querySelector(".dot");
    const monitor = document.querySelector(".console-monitor");
    const commandInput = document.querySelector(".console-command-row input");
    const sendButton = document.querySelector(".console-command-row button");
    const pollInput = document.querySelector(".console-poll-option input");
    const stateItems = document.querySelectorAll(".console-state-item strong");
    const coordinateGroups = document.querySelectorAll(".console-coordinate-group");
    let penDown = null;

    let session = null;
    let heartbeatTimer = null;
    let pollTimer = null;
    let busy = false;
    const history = [];

    function setConnection(state, text) {
        if (stateText) stateText.textContent = text;
        if (stateDot) {
            stateDot.className = "dot " + ({
                idle: "console-dot-idle",
                connecting: "console-dot-busy",
                connected: "console-dot-connected",
                busy: "console-dot-busy",
                error: "console-dot-error"
            }[state] || "console-dot-idle");
        }
        if (connectButton) connectButton.textContent = session ? "Відключитись" : "Підключитись";
    }

    function logLine(text, kind = "") {
        if (!monitor) return;
        const placeholder = monitor.querySelector(".console-placeholder");
        if (placeholder) placeholder.remove();
        const row = document.createElement("div");
        row.className = "console-line" + (kind ? " " + kind : "");
        row.textContent = text;
        monitor.appendChild(row);
        while (monitor.children.length > 12) monitor.firstElementChild.remove();
        monitor.scrollTop = monitor.scrollHeight;
    }

    async function post(path, data = {}) {
        const response = await fetch(API + path, {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify(data),
            cache: "no-store"
        });
        let result;
        try { result = await response.json(); }
        catch (_) { throw new Error("Некоректна відповідь сервера"); }
        if (!response.ok) throw new Error(result.status || ("HTTP " + response.status));
        return result;
    }

    function stopTimers() {
        if (heartbeatTimer) clearInterval(heartbeatTimer);
        if (pollTimer) clearInterval(pollTimer);
        heartbeatTimer = pollTimer = null;
    }

    function startHeartbeat() {
        heartbeatTimer = setInterval(async () => {
            if (session === null) return;
            try { await post("/heartbeat", { session }); }
            catch (error) { loseSession(error.message); }
        }, 5000);
    }

    function loseSession(reason) {
        stopTimers();
        session = null;
        busy = false;
        setConnection("idle", "Відключено" + (reason ? " (" + reason + ")" : ""));
    }

    async function connect() {
        if (busy) return;
        busy = true;
        setConnection("connecting", "Підключення…");
        try {
            const result = await post("/connect");
            if (result.status !== "connected") throw new Error(result.status || "Помилка підключення");
            session = result.session;
            setConnection("connected", "Підключено");
            logLine("— Підключено до GRBL —", "console-system");
            startHeartbeat();
            togglePolling();
        } catch (error) {
            setConnection("error", error.message === "busy" ? "Зайнято іншим власником" : "Помилка: " + error.message);
            logLine("Помилка підключення: " + error.message, "console-error");
        } finally { busy = false; }
    }

    async function disconnect() {
        if (busy || session === null) return;
        busy = true;
        const oldSession = session;
        stopTimers();
        try {
            await post("/disconnect", { session: oldSession });
            logLine("— З'єднання закрито —", "console-system");
        } catch (error) {
            logLine("Помилка відключення: " + error.message, "console-error");
        } finally {
            session = null;
            busy = false;
            setConnection("idle", "Відключено");
        }
    }

    async function sendCommand(command) {
        if (session === null || busy || !command.trim()) return;
        const value = command.trim();
        busy = true;
        logLine("> " + value, "console-command");
        try {
            const result = await post("/send", { session, command: value });
            (result.lines || []).forEach(line => logLine(line, line.startsWith("error:") || line.startsWith("ALARM:") ? "console-error" : "console-response"));
            if (result.status !== "ok") throw new Error(result.status);
            if (/^M5\\b/i.test(value)) { penDown = false; if (stateItems[1]) stateItems[1].textContent = "Вгору"; }
            if (/^M3\\b/i.test(value)) { penDown = true; if (stateItems[1]) stateItems[1].textContent = "Вниз"; }
            if (!history.includes(value)) history.unshift(value);
        } catch (error) {
            logLine("Помилка: " + error.message, "console-error");
        } finally { busy = false; }
    }

    async function realtime(command) {
        if (session === null || busy) return;
        busy = true;
        logLine("> " + (command === "\x18" ? "Ctrl-X" : command), "console-command");
        try {
            const result = await post("/realtime", { session, command });
            if (result.status !== "sent") throw new Error(result.status);
        } catch (error) {
            logLine("Помилка: " + error.message, "console-error");
        } finally { busy = false; }
    }

    async function pollStatus() {
        if (session === null || busy) return;
        busy = true;
        try {
            const result = await post("/status", { session });
            (result.lines || []).forEach(line => {
                logLine(line, "console-response");
                if (line.startsWith("<")) updateMachineState(line);
            });
        } catch (error) {
            logLine("Опитування: " + error.message, "console-error");
        } finally { busy = false; }
    }

    function updateMachineState(line) {
        const fields = line.replace(/^</, "").replace(/>$/, "").split("|");
        if (stateItems[0]) stateItems[0].textContent = fields[0] || "—";
        for (const field of fields.slice(1)) {
            if (field.startsWith("MPos:") || field.startsWith("WPos:")) {
                const values = field.slice(5).split(",");
                const group = field.startsWith("MPos:") ? coordinateGroups[0] : coordinateGroups[1];
                group?.querySelectorAll(".console-axis-values strong").forEach((node, index) => {
                    node.textContent = values[index] ?? "—";
                });
            } else if (field.startsWith("FS:") && stateItems[3]) {
                const feed = field.slice(3).split(",")[0];
                stateItems[3].textContent = feed + " мм/хв";
            }
        }
    }

    function togglePolling() {
        if (pollTimer) clearInterval(pollTimer);
        pollTimer = null;
        if (pollInput?.checked && session !== null) {
            pollTimer = setInterval(pollStatus, 300);
        }
    }

    connectButton?.addEventListener("click", () => session === null ? connect() : disconnect());
    sendButton?.addEventListener("click", () => {
        if (commandInput) {
            const value = commandInput.value;
            commandInput.value = "";
            sendCommand(value);
        }
    });
    commandInput?.addEventListener("keydown", event => {
        if (event.key === "Enter") {
            event.preventDefault();
            sendButton?.click();
        }
    });

    const shortcuts = new Map([
        ["$I · Інформація", () => sendCommand("$I")],
        ["$$ · Параметри", () => sendCommand("$$")],
        ["$G · Режими", () => sendCommand("$G")],
        ["? · Стан", pollStatus],
        ["Пауза · !", () => realtime("!")],
        ["Продовжити · ~", () => realtime("~")],
        ["Скидання · Ctrl-X", () => realtime("\x18")],
        ["Homing · $H", () => sendCommand("$H")],
        ["Перо вгору · M5", () => sendCommand("M5")],
        ["Перо вниз · M3", () => sendCommand("M3")]
    ]);
    document.querySelectorAll(".console-shortcut-buttons button").forEach(button => {
        const action = shortcuts.get(button.textContent.trim());
        if (action) button.addEventListener("click", action);
        else if (button.textContent.includes("Відкрити GRBL")) button.addEventListener("click", () => { window.location.href = "/grbl.html"; });
    });

    pollInput?.addEventListener("change", togglePolling);
    setConnection("idle", "Відключено");

    window.addEventListener("pagehide", () => {
        if (session === null) return;
        const payload = JSON.stringify({ session });
        fetch(API + "/disconnect", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: payload,
            keepalive: true
        }).catch(() => {});
        stopTimers();
        session = null;
    });
})();