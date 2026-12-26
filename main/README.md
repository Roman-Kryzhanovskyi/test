# ESP32 HP 7475A Network Plotter — каталог компонента `main`

Це перероблений каталог `main` для наданого ESP-IDF проєкту. Це не повний корінь ESP-IDF: кореневі `CMakeLists.txt`, `sdkconfig`, `partitions.csv` та каталог `web` у вихідному архіві відсутні.

## Структура

```text
main/
  main.c                 # згруповані параметри та запуск модулів
  wifi_manager.c/.h      # Wi-Fi AP+STA та HTTP API
  mdns_service.c/.h      # mDNS оголошення
  printer_tcp.c/.h       # RAW TCP сервер друку, типово порт 9100
  wsd_service.c/.h       # WS-Discovery + обмін WSD/WS-Print metadata
  upnp_service.c/.h      # UPnP/SSDP, зараз вимкнений
  net_sniffer.c/.h       # перехоплення вхідних пакетів STA з передачею в lwIP
  CMakeLists.txt
  backup/main_old.c      # резервна копія, не входить до збірки
  tools/                 # тестові утиліти для ПК
```

## Параметри

Прикладні `#define` зібрані на початку `main.c` і згруповані за модулями. У заголовках модулів відповідні параметри мають `#ifndef`-значення за замовчуванням. `main.c` передає активні налаштування через конфігураційні структури; макроси з `main.c` не поширюються на інші окремо компільовані `.c`.

## Поточний стан мережевих служб

- **UPnP/SSDP вимкнено:** `UPNP_ENABLE` встановлено в `0`. UPnP модуль залишено у проєкті, але `main.c` не викликає його `init/start` і не реєструє його HTTP handler. SSDP `M-SEARCH`/`NOTIFY` не повинні надсилатися.
- **WSD увімкнено:** UDP/3702, multicast `239.255.255.250`; модуль надсилає `Hello`, відповідає на сумісні `Probe` та `Resolve` повідомленнями `ProbeMatches`/`ResolveMatches`.
- В `ProbeMatches`/`Hello` оголошуються `wsdp:Device` та `wprt:PrintDeviceType`.
- WSD metadata описує `ThisModel` з `pnpx:DeviceCategory=Printers` і окремий Hosted endpoint типу `wprt:PrinterServiceType`.
- HTTP endpoint обробляє WS-Transfer `Get` (metadata) та WS-Print `GetPrinterElements`.
- **Це ще не повна реалізація WS-Print для відправлення завдань.** Операції `CreatePrintJob`, `SendDocument`, `AddDocument`, керування чергою та події не реалізовані. Фактичний канал передачі даних у цьому проєкті залишається RAW TCP/9100.
- mDNS працює окремо від WSD.

WSD metadata endpoint:

`/StableWSDiscoveryEndpoint/schemas-xmlsoap-org_ws_2005_04_discovery`

Вебінтерфейс обслуговується тим самим HTTP-сервером на порту 80.

## Перевірка в Windows 7

Важливо розрізняти різні вікна Windows:

- **Network Explorer** показує мережеві пристрої та їх категорії.
- Вікно **Browse for a network printer** у майстрі додавання принтера шукає опубліковані/спільні черги друку на інших комп'ютерах. Воно не є загальним списком WSD пристроїв.
- Для пошуку WSD пристрою використовуй **Control Panel → Devices and Printers → Add a device**. Якщо потрібно створити чергу з RAW-транспортом, додавай принтер через Standard TCP/IP Port, RAW, порт 9100, і вибирай встановлений HP 7475A driver.

## Інші обмеження

У вихідниках немає завершеної реалізації HP-GL → G-code і зв'язку з GRBL. `printer_tcp.c` приймає байти TCP і наразі передає їх у наявний обробник/журнал; повний друкарський конвеєр ще належить реалізувати.

## Інтеграція

Замінити вміст наявного каталогу `main` цими файлами. Кореневий ESP-IDF проєкт і каталог `web` залишити на місці: `CMakeLists.txt` компонента формує LittleFS image з `../web`. `backup/main_old.c` не додавати до `SRCS`.

## Перевірка цієї редакції

- Перевірено синтаксис `wsd_service.c` за допомогою GCC із заглушками ESP-IDF/lwIP API.
- XML metadata та `GetPrinterElementsResponse` перевірені парсером XML на коректну структуру.
- Це не замінює повну збірку `idf.py build` у встановленому ESP-IDF та перевірку на Windows 7.

## WSD metadata endpoint correction (current revision)

- UPnP/SSDP remains disabled (`UPNP_ENABLE = 0`).
- The WSD printer hosted-service EndpointReference now points to the reachable WSD HTTP XAddr.
- The hosted printer service has its own stable ServiceId (the configured printer-service UUID).
- The non-standard `wsdp:ServiceAddress` element was removed.
- PnP-X `CompatibleId` for the WS-Print service is included in the Hosted metadata.
- A Windows request to the old `/upnp/device.xml` path is not the WSD endpoint; it can be a cached UPnP LOCATION from an earlier firmware revision.
