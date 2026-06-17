package simpleperf.example.kotlin

import androidx.appcompat.app.AppCompatActivity
import android.os.Bundle

class SleepActivity : AppCompatActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_sleep)
        createRunSleepThread()
    }

    fun createRunSleepThread() {
        object : Thread() {
            var counter = 0
            var totalRunTimeInNs: Long = 0
            var totalSleepTimeInNs: Long = 0

            fun runFunction(): Long {
                val startTimeInNs = System.nanoTime()
                var i = 0
                while (i < 10000000) {
                    counter = callFunction(counter)
                    i++
                }
                return System.nanoTime() - startTimeInNs
            }

            fun sleepFunction(sleepTimeInNs: Long): Long {
                val startTimeInNs = System.nanoTime()
                sleep(sleepTimeInNs / 1000000, (sleepTimeInNs % 1000000).toInt())
                return System.nanoTime() - startTimeInNs
            }

            override fun run() {
                while (true) {
                    totalRunTimeInNs += runFunction()
                    if (totalSleepTimeInNs < totalRunTimeInNs) {
                        totalSleepTimeInNs += sleepFunction(totalRunTimeInNs - totalSleepTimeInNs)
                    }
                }
            }

            fun callFunction(i: Int): Int {
                return i + 1
            }
        }.start()
    }
}