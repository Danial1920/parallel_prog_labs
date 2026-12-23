# Распределенные и параллельные вычисления

[Лабораторная работа № 1 по POSIX Threads](lab1/README.md) включает три задачи: множество Мандельброта, моделирование N тел и сравнение блокировок чтения-записи.

[Отчёт PDF](lab1/report/lab1_report.pdf) · [Отчёт DOCX](lab1/report/lab1_report.docx) · [Основные замеры](lab1/results/m3/summary.csv) · [Контрольные замеры](lab1/results/recheck/summary.csv)

## Структура лабораторной работы

| Каталог | Содержание |
| --- | --- |
| [mandelbrot](lab1/mandelbrot/) | Генерация точек множества Мандельброта и тесты |
| [nbody](lab1/nbody/) | Моделирование N тел, пример и проверка точности |
| [rwlock](lab1/rwlock/) | Своя и библиотечная блокировки чтения-записи на одном списке |
| [common](lab1/common/) | Таймер, генератор чисел и атомарная запись CSV |
| [scripts](lab1/scripts/) | Повторение замеров и построение графиков |
| [results](lab1/results/) | Сырые данные, сводки, графики и примеры CSV |
| [report](lab1/report/) | Отчёт в PDF и DOCX |

## Сборка и тестирование

Нужны компилятор C11 с Pthreads, Make и Python 3.10 или новее.

Если репозитория ещё нет на компьютере, выполните в терминале следующие команды.

```sh
git clone https://github.com/Danial1920/parallel_prog_labs.git
cd parallel_prog_labs
make -C lab1
make -C lab1 test
```

Если репозиторий уже скачан, откройте его корневую папку `parallel_prog_labs` и выполните последние две команды. Параметр `-C lab1` указывает Make на папку, где находится `Makefile`.
