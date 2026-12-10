// Скопируйте этот файл в secrets.h и впишите данные своей сети.
// secrets.h в git не попадает (см. .gitignore).
#pragma once

#define WIFI_SSID "ИМЯ_СЕТИ"
#define WIFI_PASS "ПАРОЛЬ"

// Прошивка по воздуху. Имя устройства в сети и пароль на загрузку.
// Пустая строка — без пароля: тогда прошить экран сможет любой в вашей сети.
#define OTA_HOSTNAME "esp32-camscreen"
#define OTA_PASS ""
