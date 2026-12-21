#include <EEPROM.h>                        // библиотека для энергонезависимой памяти

// ---------- ПИНЫ (строго по таблице подключения) ----------
const byte RED_PIN     = 9;                // красный канал RGB (PWM)
const byte GREEN_PIN   = 10;               // зелёный канал RGB (PWM)
const byte SPEAKER_PIN = 11;               // динамик
const byte BUTTON_PIN  = 12;               // кнопка отключения звука
const byte SEG_PINS[7]   = {6, 7, 8, 13, A0, A1, A2};  // сегменты a, b, c, d, e, f, g
const byte DIGIT_PINS[3] = {A3, A4, A5};   // разряды 2, 3, 4 (сотни, десятки, единицы)

// ---------- НАСТРОЙКИ ----------
const unsigned long PING_PERIOD = 60;      // пауза между опросами датчиков, мс
const unsigned long ECHO_TIMEOUT = 25000;  // таймаут pulseIn: 25 мс = 25000 мкс
const unsigned long SEND_PERIOD = 200;     // период отправки в UART, мс
const unsigned long BEEP_LENGTH = 50;      // длительность одного писка, мс
const unsigned int  BEEP_FREQ = 1000;      // частота писка, Гц
const int EEPROM_ADDR = 0;                 // ячейка EEPROM, где хранится "звук выключен"

// ---------- РЕЖИМЫ ----------
enum Mode { SILENT, BEEPING, CONTINUOUS, MUTED, SENSOR_ERROR };  // тишина, писк, сплошной, выключен, ошибка
Mode mode = SILENT;                        // текущий режим
bool muted = false;                        // true, если звук отключён кнопкой

// ---------- ДАТЧИК ----------
struct Sensor {                            // всё, что нужно знать об одном датчике
  byte trig;                               // пин Trig
  byte echo;                               // пин Echo
  int buf[5];                              // 5 последних измерений для медианы
  byte pos;                                // куда записать следующее измерение
  byte count;                              // сколько измерений уже накоплено (0..5)
  byte noEcho;                             // сколько раз подряд не было эха
  byte outRange;                           // сколько раз подряд значение вне 2..400 см
  int dist;                                // расстояние после фильтра, -1 = данных нет
  bool error;                              // true, если эха не было 10 раз подряд
};
Sensor front = {2, 3, {0}, 0, 0, 0, 0, -1, false};  // передний: Trig D2, Echo D3
Sensor rear  = {4, 5, {0}, 0, 0, 0, 0, -1, false};  // задний: Trig D4, Echo D5

// ---------- ИНДИКАТОР ----------
// Каждый бит = один сегмент, порядок битов справа налево: a, b, c, d, e, f, g
const byte NUMBERS[10] = {                 // рисунки цифр 0..9
  0b0111111, 0b0000110, 0b1011011, 0b1001111, 0b1100110,   // 0 1 2 3 4
  0b1101101, 0b1111101, 0b0000111, 0b1111111, 0b1101111    // 5 6 7 8 9
};
const byte CH_E = 0b1111001;               // буква E
const byte CH_r = 0b1010000;               // буква r
const byte CH_F = 0b1110001;               // буква F (front, передний)
const byte CH_b = 0b1111100;               // буква b (back, задний)
const byte CH_MINUS = 0b1000000;           // минус (нет данных)
const byte CH_EMPTY = 0;                   // пустой разряд
volatile byte screen[3] = {0, 0, 0};       // что сейчас показывать на 3 разрядах

// Прерывание таймера 0, срабатывает примерно раз в 1 мс.
// Благодаря ему индикатор не мерцает, даже пока pulseIn() ждёт эхо.
ISR(TIMER0_COMPA_vect) {
  static unsigned long lastSwitch = 0;     // когда последний раз меняли разряд
  static byte digit = 0;                   // какой разряд сейчас горит
  if (millis() - lastSwitch < 3) return;   // ещё не прошло 3 мс - выходим
  lastSwitch = millis();                   // запоминаем время переключения
  digitalWrite(DIGIT_PINS[digit], HIGH);   // гасим старый разряд (общий катод: HIGH = выкл)
  digit = (digit + 1) % 3;                 // переходим к следующему: 0, 1, 2, 0...
  for (byte i = 0; i < 7; i++) {           // перебираем 7 сегментов
    digitalWrite(SEG_PINS[i], bitRead(screen[digit], i));  // включаем нужные по битам
  }
  digitalWrite(DIGIT_PINS[digit], LOW);    // зажигаем новый разряд (LOW = вкл)
}

// Медиана: сортируем копию измерений и берём среднее по порядку
int median(const Sensor &s) {
  int t[5];                                // временная копия, чтобы не портить буфер
  for (byte i = 0; i < s.count; i++) {     // берём все накопленные значения
    int value = s.buf[i];                  // очередное значение
    int j = i;                             // позиция, куда его вставить
    while (j > 0 && t[j - 1] > value) {    // пока слева стоит число больше
      t[j] = t[j - 1];                     // сдвигаем его вправо
      j--;                                 // и идём левее
    }
    t[j] = value;                          // ставим значение на своё место
  }
  return t[s.count / 2];                   // средний элемент и есть медиана
}

// Одно измерение одним датчиком
void measure(Sensor &s) {
  digitalWrite(s.trig, LOW);               // сначала чистый низкий уровень
  delayMicroseconds(2);                    // 2 мкс паузы
  digitalWrite(s.trig, HIGH);              // начинаем импульс запуска
  delayMicroseconds(12);                   // держим чуть дольше нужных 10 мкс
  digitalWrite(s.trig, LOW);               // заканчиваем импульс
  unsigned long time = pulseIn(s.echo, HIGH, ECHO_TIMEOUT);  // длина эха, 0 = не дождались

  if (time == 0) {                         // эха нет
    if (s.noEcho < 10) s.noEcho++;         // считаем промахи, но не больше 10
    if (s.noEcho == 10) {                  // 10 раз подряд
      s.error = true;                      // датчик считается неисправным
      s.count = s.pos = 0;                 // старые измерения выбрасываем
      s.dist = -1;                         // расстояния нет
    }
    return;                                // дальше считать нечего
  }
  s.noEcho = 0;                            // эхо есть - счётчик промахов сбрасываем
  s.error = false;                         // и ошибку снимаем

  int cm = (time + 28) / 56;               // эхо в см (+28 = округление); по теории / 58, но прерывания крадут у pulseIn ~4 %
  if (cm < 2 || cm > 400) {                // вне рабочего диапазона - отбрасываем
    if (s.outRange < 5) s.outRange++;      // считаем такие случаи
    if (s.outRange == 5) {                 // 5 подряд: препятствие реально ушло
      s.count = s.pos = 0;                 // забываем старые значения
      s.dist = -1;                         // чтобы не показывать устаревшее
    }
    return;                                // это значение в фильтр не идёт
  }
  s.outRange = 0;                          // значение нормальное
  s.buf[s.pos] = cm;                       // кладём его в буфер
  s.pos = (s.pos + 1) % 5;                 // сдвигаем позицию по кругу
  if (s.count < 5) s.count++;              // увеличиваем количество, максимум 5
  s.dist = median(s);                      // пересчитываем медиану
}

// Расстояние до ближайшего препятствия
int getNearest() {
  if (front.dist < 0) return rear.dist;    // у переднего нет данных - берём задний
  if (rear.dist < 0) return front.dist;    // у заднего нет данных - берём передний
  return min(front.dist, rear.dist);       // есть оба - берём меньшее
}

// Кнопка с защитой от дребезга
void updateButton() {
  static bool lastRaw = HIGH;              // прошлое "сырое" состояние
  static bool stable = HIGH;               // подтверждённое состояние
  static unsigned long changedAt = 0;      // когда сигнал менялся
  bool raw = digitalRead(BUTTON_PIN);      // читаем кнопку (LOW = нажата)
  if (raw != lastRaw) {                    // сигнал изменился
    lastRaw = raw;                         // запоминаем новое значение
    changedAt = millis();                  // и время изменения
  }
  if (millis() - changedAt >= 30 && raw != stable) {  // держится 30 мс - это не дребезг
    stable = raw;                          // принимаем новое состояние
    if (stable == LOW) {                   // реагируем только на нажатие
      muted = !muted;                      // переключаем звук вкл/выкл
      EEPROM.update(EEPROM_ADDR, muted);   // сохраняем в EEPROM
    }
  }
}

// Выбор режима по расстоянию
void updateMode(int nearest) {
  if (muted) mode = MUTED;                                 // звук выключен кнопкой
  else if (nearest >= 0 && nearest < 20) mode = CONTINUOUS;   // ближе 20 см
  else if (nearest >= 0 && nearest <= 100) mode = BEEPING;    // от 20 до 100 см
  else if (front.error || rear.error) mode = SENSOR_ERROR;    // опасности нет, но датчик сломан
  else mode = SILENT;                                      // дальше 100 см - тишина
}

// Включение и выключение тона только при смене состояния
void setSound(bool on) {
  static bool playing = false;             // играет ли звук сейчас
  if (on == playing) return;               // ничего не изменилось
  playing = on;                            // запоминаем новое состояние
  if (on) tone(SPEAKER_PIN, BEEP_FREQ);    // включаем тон
  else noTone(SPEAKER_PIN);                // выключаем тон
}

// Звук без delay(): всё на millis()
void updateSound(int nearest) {
  static unsigned long beepStart = 0;      // когда начался последний писк
  if (mode == CONTINUOUS) {                // очень близко
    setSound(true);                        // пищим непрерывно
  } else if (mode == BEEPING) {            // средняя зона
    unsigned long interval = 100 + (nearest - 20) * 6;     // 20 см -> 100 мс, 100 см -> 580 мс
    if (millis() - beepStart >= interval) beepStart = millis();  // пора начать новый писк
    setSound(millis() - beepStart < BEEP_LENGTH);          // звучит только первые 50 мс
  } else {                                 // SILENT, MUTED, SENSOR_ERROR
    setSound(false);                       // тишина
  }
}

// Плавный цвет: зелёный (100 см) -> жёлтый (60 см) -> красный (20 см)
void updateColor(int nearest) {
  if (front.error && rear.error) {         // оба датчика не работают
    analogWrite(RED_PIN, 0);               // гасим красный
    analogWrite(GREEN_PIN, 0);             // гасим зелёный
    return;                                // выходим
  }
  int d = 100;                             // если данных нет - считаем, что далеко
  if (nearest >= 0) d = constrain(nearest, 20, 100);       // ограничиваем диапазоном 20..100
  int red = constrain((100 - d) * 255 / 40, 0, 255);       // растёт от 100 до 60 см
  int green = constrain((d - 20) * 255 / 40, 0, 255);      // падает от 60 до 20 см
  analogWrite(RED_PIN, red);               // PWM на красный
  analogWrite(GREEN_PIN, green);           // PWM на зелёный
}

// Подготовка картинки для индикатора
void showSymbols(byte left, byte middle, byte right) {
  screen[0] = left;                        // левый разряд
  screen[1] = middle;                      // средний разряд
  screen[2] = right;                       // правый разряд
}

void updateScreen(int nearest) {           // решаем, что показать на индикаторе
  bool anyError = front.error || rear.error;               // сломан хотя бы один
  bool bothError = front.error && rear.error;              // сломаны оба
  byte frame = (millis() / 800) % 3;       // кадр 0, 1, 2, меняется каждые 800 мс

  if (bothError || (anyError && frame == 1)) {             // пора показать ошибку
    showSymbols(CH_E, CH_r, CH_r);                         // "Err"
  } else if (anyError && frame == 0) {                     // перед Err показываем, где она
    showSymbols(front.error ? CH_F : CH_b, CH_EMPTY, CH_EMPTY);  // F = передний, b = задний
  } else if (nearest < 0) {                                // данных нет
    showSymbols(CH_MINUS, CH_MINUS, CH_MINUS);             // "---"
  } else {                                                 // обычный показ расстояния
    byte hundreds = nearest >= 100 ? NUMBERS[nearest / 100] : CH_EMPTY;      // сотни без лишнего нуля
    byte tens = nearest >= 10 ? NUMBERS[(nearest / 10) % 10] : CH_EMPTY;     // десятки без лишнего нуля
    showSymbols(hundreds, tens, NUMBERS[nearest % 10]);    // единицы показываем всегда
  }
}

// Печать одного датчика в UART
void printSensor(const char *name, const Sensor &s) {
  Serial.print(name);                      // "front:" или "rear:"
  if (s.error) Serial.print("Err");        // датчик неисправен
  else if (s.dist < 0) Serial.print("---");  // нет данных в диапазоне
  else Serial.print(s.dist);               // расстояние в см
}

void setup() {                              // выполняется один раз при старте
  Serial.begin(9600);                      // запускаем UART на 9600 бод
  pinMode(front.trig, OUTPUT);             // Trig переднего - выход
  pinMode(front.echo, INPUT);              // Echo переднего - вход
  pinMode(rear.trig, OUTPUT);              // Trig заднего - выход
  pinMode(rear.echo, INPUT);               // Echo заднего - вход
  pinMode(RED_PIN, OUTPUT);                // красный - выход
  pinMode(GREEN_PIN, OUTPUT);              // зелёный - выход
  pinMode(SPEAKER_PIN, OUTPUT);            // динамик - выход
  pinMode(BUTTON_PIN, INPUT_PULLUP);       // кнопка с внутренней подтяжкой к +5 В
  for (byte i = 0; i < 7; i++) pinMode(SEG_PINS[i], OUTPUT);  // сегменты - выходы
  for (byte i = 0; i < 3; i++) {           // для каждого разряда
    pinMode(DIGIT_PINS[i], OUTPUT);        // пин разряда - выход
    digitalWrite(DIGIT_PINS[i], HIGH);     // сначала разряд погашен
  }
  muted = (EEPROM.read(EEPROM_ADDR) == 1); // восстанавливаем состояние звука
  OCR0A = 128;                             // момент срабатывания прерывания таймера 0
  TIMSK0 |= _BV(OCIE0A);                   // разрешаем это прерывание (millis не ломается)
}

void loop() {                               // повторяется бесконечно
  static unsigned long lastPing = 0;       // время прошлого измерения
  static unsigned long lastSend = 0;       // время прошлой отправки в UART
  static bool frontTurn = true;            // чья очередь измерять

  if (millis() - lastPing >= PING_PERIOD) {  // прошло 60 мс
    lastPing = millis();                   // запоминаем время
    if (frontTurn) measure(front);         // сейчас передний
    else measure(rear);                    // или задний (никогда одновременно)
    frontTurn = !frontTurn;                // в следующий раз другой
  }

  int nearest = getNearest();              // ближайшее препятствие
  updateButton();                          // проверяем кнопку
  updateMode(nearest);                     // выбираем режим
  updateSound(nearest);                    // управляем звуком
  updateColor(nearest);                    // управляем цветом RGB
  updateScreen(nearest);                   // готовим цифры для индикатора

  if (millis() - lastSend >= SEND_PERIOD) {  // прошло 200 мс
    lastSend = millis();                   // запоминаем время
    printSensor("front:", front);          // передний датчик
    Serial.print(' ');                     // пробел между ними
    printSensor("rear:", rear);            // задний датчик
    Serial.println();                      // перевод строки
  }
}
