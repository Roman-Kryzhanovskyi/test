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
    const jogStepInput = document.querySelector("#jog-step");
    const jogFeedInput = document.querySelector("#jog-feed");
    let penDown = null;
    let jogTimer = null;
    let jogGeneration = 0;
    let jogRequestActive = false;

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
        const followOutput = monitor.scrollHeight - monitor.scrollTop - monitor.clientHeight < 8;
        const row = document.createElement("div");
        row.className = "console-line" + (kind ? " " + kind : "");
        row.textContent = text;
        monitor.appendChild(row);
        while (monitor.children.length > 50) monitor.firstElementChild.remove();
        if (followOutput) monitor.scrollTop = monitor.scrollHeight;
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
        stopJog(true);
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
        if (session === null) return;
        logLine("> " + (command === "\x18" ? "Ctrl-X" : command), "console-command");
        try {
            const result = await post("/realtime", { session, command });
            if (result.status !== "sent") throw new Error(result.status);
        } catch (error) {
            logLine("Помилка: " + error.message, "console-error");
        }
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

    function jogParameters() {
        const step = Number(jogStepInput?.value);
        const feed = Number(jogFeedInput?.value);
        if (!Number.isFinite(step) || step < 0.01 || step > 100 ||
            !Number.isFinite(feed) || feed < 1 || feed > 10000) {
            throw new Error("Крок: 0,01–100 мм; швидкість: 1–10000 мм/хв");
        }
        return { step, feed };
    }

    function stopJog(sendCancel) {
        const wasActive = jogTimer !== null || jogRequestActive;
        jogGeneration++;
        if (jogTimer !== null) clearTimeout(jogTimer);
        jogTimer = null;
        jogRequestActive = false;
        if (sendCancel && wasActive && session !== null) {
            post("/realtime", { session, command: "jog_cancel" })
                .catch(error => logLine("Jog stop: " + error.message, "console-error"));
        }
    }

    async function jogCycle(direction, generation) {
        if (session === null || generation !== jogGeneration) return;
        let params;
        try { params = jogParameters(); }
        catch (error) {
            logLine("Jog: " + error.message, "console-error");
            stopJog(false);
            return;
        }
        jogRequestActive = true;
        const axis = direction[0];
        const sign = direction[1];
        const command = "$J=G91 G21 " + axis + sign + params.step + " F" + params.feed;
        try {
            const result = await post("/send", { session, command });
            (result.lines || []).forEach(line => logLine(line, line.startsWith("error:") || line.startsWith("ALARM:") ? "console-error" : "console-response"));
            if (result.status !== "ok") throw new Error(result.status);
        } catch (error) {
            if (generation === jogGeneration) {
                logLine("Jog: " + error.message, "console-error");
                stopJog(true);
            }
            return;
        } finally {
            jogRequestActive = false;
        }
        if (session !== null && generation === jogGeneration) {
            jogTimer = setTimeout(() => {
                jogTimer = null;
                jogCycle(direction, generation);
            }, 120);
        }
    }

    function startJog(direction) {
        if (session === null || busy || jogTimer !== null || jogRequestActive) return;
        try { jogParameters(); }
        catch (error) { logLine("Jog: " + error.message, "console-error"); return; }
        jogGeneration++;
        const generation = jogGeneration;
        logLine("> Jog " + direction[0] + direction[1], "console-command");
        jogCycle(direction, generation);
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
        ["Обнулити робочі координати", () => {
            if (window.confirm("Обнулити X та Y робочої системи координат у поточному положенні?")) {
                sendCommand("G10 L20 P0 X0 Y0");
            }
        }],
        ["Перо вгору · M5", () => sendCommand("M5")],
        ["Перо вниз · M3", () => sendCommand("M3")]
    ]);
    document.querySelectorAll(".console-shortcut-buttons button").forEach(button => {
        const action = shortcuts.get(button.textContent.trim());
        if (action) button.addEventListener("click", action);
        else if (button.textContent.includes("Відкрити GRBL")) button.addEventListener("click", () => { window.location.href = "/grbl.html"; });
    });

    pollInput?.addEventListener("change", togglePolling);

    const jogDirections = [
        [".jog-left", "X", "-"],
        [".jog-right", "X", "+"],
        [".jog-up", "Y", "+"],
        [".jog-down", "Y", "-"]
    ];
    jogDirections.forEach(([selector, axis, sign]) => {
        const button = document.querySelector(selector);
        if (!button) return;
        button.addEventListener("contextmenu", event => event.preventDefault());
        button.addEventListener("pointerdown", event => {
            if (event.button !== 0) return;
            event.preventDefault();
            if (session === null || busy) return;
            button.setPointerCapture?.(event.pointerId);
            startJog([axis, sign]);
        });
        const release = () => stopJog(true);
        button.addEventListener("pointerup", release);
        button.addEventListener("pointercancel", release);
        button.addEventListener("lostpointercapture", release);
    });
    window.addEventListener("blur", () => stopJog(true));
    document.addEventListener("visibilitychange", () => {
        if (document.hidden) stopJog(true);
    });

    setConnection("idle", "Відключено");

    window.addEventListener("pagehide", () => {
        if (session === null) return;
        stopJog(true);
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