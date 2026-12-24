| stage | samples | share | CPU us per order |
|---|--:|--:|--:|
| feed (UDP) | 1079 | 33.8% | 3.97 |
| send (TCP) | 1616 | 50.6% | 5.94 |
| receive (TCP) | 230 | 7.2% | 0.85 |
| wait (poll) | 30 | 0.9% | 0.11 |
| decode | 0 | 0.0% | 0.00 |
| order id map | 165 | 5.2% | 0.61 |
| matching | 25 | 0.8% | 0.09 |
| other | 50 | 1.6% | 0.18 |
| total | 3195 | 100.0% | 11.75 |

Samples under ICMP handling, already counted above: 0.
