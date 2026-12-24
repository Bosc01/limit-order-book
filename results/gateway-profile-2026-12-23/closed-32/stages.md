| stage | samples | share | CPU us per order |
|---|--:|--:|--:|
| feed (UDP) | 818 | 26.2% | 2.28 |
| send (TCP) | 1737 | 55.7% | 4.84 |
| receive (TCP) | 248 | 8.0% | 0.69 |
| wait (poll) | 32 | 1.0% | 0.09 |
| decode | 2 | 0.1% | 0.01 |
| order id map | 177 | 5.7% | 0.49 |
| matching | 36 | 1.2% | 0.10 |
| other | 67 | 2.1% | 0.19 |
| total | 3117 | 100.0% | 8.69 |

Samples under ICMP handling, already counted above: 218.
