# Artificial Haiku - C/POSIX

Проектът е реализиран на C за Linux/WSL среда и използва:

- TCP sockets за комуникация между Майстори, Студенти и Библиотекар.
- `pthread` нишки за паралелно обслужване на връзки.
- `SIGINT` за спиране с `Ctrl+C`.
- стандартни файлове за речници и логове.

Основните програми са:

- `src/master_service.c` - услуга, която управлява множество Хайку Майстори.
- `src/master_daemon.c` - стартира Майстор услугата като истински Linux демон.
- `src/masterctl.c` - изпраща управляващи команди към демона през именувана тръба.
- `src/student.c` - Студент клиент, който събира думи и печата редове 5/7/5.
- `src/librarian.c` - Библиотекар, който записва готови хайкута в лог файл.

## 1. Подготвяне на средата

Най-лесно е през Linux или WSL. На Ubuntu/WSL:

```bash
sudo apt update
sudo apt install build-essential
```

Ако си на Windows и нямаш WSL:

```powershell
wsl --install
```

След инсталацията отвори Ubuntu терминал и влез в проекта. Проектът е в `D:\BSU\OS\project`, а пътят в WSL е:

```bash
cd /mnt/d/BSU/OS/project
```

## 2. Компилация

С `make`:

```bash
make
```

Ако нямаш `make`, компилирай директно:

```bash
gcc -Wall -Wextra -pedantic -std=c11 -O2 -o haiku_master_service src/master_service.c -pthread
gcc -Wall -Wextra -pedantic -std=c11 -O2 -o haiku_master_daemon src/master_daemon.c
gcc -Wall -Wextra -pedantic -std=c11 -O2 -o haiku_masterctl src/masterctl.c
gcc -Wall -Wextra -pedantic -std=c11 -O2 -o haiku_student src/student.c -pthread
gcc -Wall -Wextra -pedantic -std=c11 -O2 -o haiku_librarian src/librarian.c -pthread
```

## 3. Стартиране

Отвори три терминала в папката на проекта.

### Терминал 1: Библиотекар

```bash
./haiku_librarian --host 127.0.0.1 --port 9000 --log haiku_library.log
```

### Терминал 2: Майстор демон

```bash
./haiku_master_daemon --log haiku_master.log --master nature:dictionaries/nature.txt:1:7001 --master city:dictionaries/city.txt:2:7002
```

Командата стартира истински Linux демон чрез `fork()`, `setsid()` и отделяне от терминала. Демонът създава:

- `/tmp/haiku-master.fifo` - именувана тръба за управляващи команди.
- `/tmp/haiku-master.pid` - PID файл.
- `haiku_master.log` - лог на Майстор услугата.

Демонът се управлява в реално време чрез `haiku_masterctl`:

```bash
./haiku_masterctl add extra dictionaries/nature.txt 0.5 7003
./haiku_masterctl remove extra
./haiku_masterctl list
./haiku_masterctl stop
```

Резултатът от `list` се записва в `haiku_master.log`:

```bash
tail -n 20 haiku_master.log
```

За дебъгване Майстор услугата може да бъде стартирана и във foreground:

```bash
./haiku_master_service --master nature:dictionaries/nature.txt:1:7001
```

### Терминал 3: Студент

```bash
./haiku_student 127.0.0.1 7001 7002 --name student-1
```

Студентът получава думи от всички зададени портове и печата:

```text
Дума дума дума дума дума
Дума дума дума дума дума дума дума
Дума дума дума дума дума

```

След всяко готово хайку Студентът го изпраща към Библиотекаря. Логът се записва в `haiku_library.log` и съдържа време, source адрес, име на студент и текста на хайкуто.
Всеки хайку ред започва с главна буква.

## 4. Спиране

- Студент: `Ctrl+C`
- Библиотекар: `Ctrl+C`
- Майстор демон: `./haiku_masterctl stop`
- Майстор услуга във foreground: команда `quit` или `Ctrl+C`

## 5. Изчистване

```bash
make clean
```
