| stage | samples | share | CPU us per order |
|---|--:|--:|--:|
| feed (UDP) | 794 | 25.4% | 1.87 |
| send (TCP) | 1766 | 56.5% | 4.15 |
| receive (TCP) | 251 | 8.0% | 0.59 |
| wait (poll) | 69 | 2.2% | 0.16 |
| decode | 3 | 0.1% | 0.01 |
| order id map | 151 | 4.8% | 0.36 |
| matching | 20 | 0.6% | 0.05 |
| other | 70 | 2.2% | 0.16 |
| total | 3124 | 100.0% | 7.35 |

Samples under ICMP handling, already counted above: 213.
