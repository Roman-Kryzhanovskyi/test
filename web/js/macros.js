(() => {
  const list = document.getElementById('macro-list');
  const code = document.getElementById('macro-code');
  const body = document.getElementById('macro-body');
  const status = document.getElementById('macro-status');
  const form = document.getElementById('macro-form');
  let items = [];

  const message = (text, bad = false) => {
    status.textContent = text;
    status.classList.toggle('error', bad);
  };

  async function request(method, data) {
    const response = await fetch('/api/macros', {
      method,
      headers: {'Content-Type': 'application/json'},
      body: data ? JSON.stringify(data) : undefined
    });
    const result = await response.json();
    if (!response.ok) throw new Error(result.status || 'Помилка запиту');
    return result;
  }

  function render() {
    list.replaceChildren();
    if (!items.length) {
      const empty = document.createElement('p');
      empty.className = 'muted';
      empty.textContent = 'Макросів ще немає.';
      list.append(empty);
      return;
    }
    items.forEach(item => {
      const row = document.createElement('div');
      row.className = 'macro-row';
      const info = document.createElement('div');
      const name = document.createElement('strong');
      name.textContent = item.code;
      const preview = document.createElement('div');
      preview.className = 'macro-preview';
      preview.textContent = item.body;
      info.append(name, preview);
      const edit = document.createElement('button');
      edit.type = 'button'; edit.textContent = 'Редагувати';
      edit.addEventListener('click', () => {
        code.value = item.code; body.value = item.body;
        code.focus();
      });
      const remove = document.createElement('button');
      remove.type = 'button'; remove.className = 'secondary';
      remove.textContent = 'Видалити';
      remove.addEventListener('click', async () => {
        if (!confirm('Видалити макрос ' + item.code + '?')) return;
        try { await request('DELETE', {code:item.code}); await load(); message('Макрос видалено.'); }
        catch (e) { message(e.message, true); }
      });
      row.append(info, edit, remove);
      list.append(row);
    });
  }

  async function load() {
    const data = await request('GET');
    items = data.macros || [];
    render();
  }

  form.addEventListener('submit', async event => {
    event.preventDefault();
    try {
      await request('POST', {code:code.value.trim().toUpperCase(), body:body.value});
      await load();
      message('Макрос збережено в пам’яті ESP32.');
    } catch (e) { message(e.message, true); }
  });

  document.getElementById('macro-clear').addEventListener('click', () => {
    form.reset(); code.focus();
  });

  load().catch(e => message(e.message, true));
})();
