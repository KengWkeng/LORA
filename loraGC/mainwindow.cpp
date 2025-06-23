#include "mainwindow.h"
#include "./ui_mainwindow.h"

// DataStorageThread 实现 - 专用数据存储线程
DataStorageThread::DataStorageThread(QObject *parent)
    : QThread(parent), m_running(false), m_recording(false),
      m_csvStream(nullptr), m_csvFile(nullptr),
      m_autoSaveInterval(5000), m_pendingWrites(0) // 5秒自动保存间隔
{
    qDebug() << "数据存储线程对象创建 - 线程ID:" << QThread::currentThreadId();
    m_autoSaveTimer.start();
}

DataStorageThread::~DataStorageThread()
{
    // 确保线程正确停止
    if (isRunning()) {
        m_running = false;
        m_condition.wakeAll();
        wait(5000); // 等待最多5秒
    }

    // 清理资源
    closeCSVFile();
    qDebug() << "数据存储线程对象销毁";
}

void DataStorageThread::startRecording(const QString &fileName)
{
    QMutexLocker locker(&m_mutex);
    m_fileName = fileName;
    m_recording = true;

    if (!m_running) {
        m_running = true;
        start();
    }

    m_condition.wakeAll();
    qDebug() << "数据存储线程：开始记录到文件" << fileName;
}

void DataStorageThread::stopRecording()
{
    QMutexLocker locker(&m_mutex);
    m_recording = false;
    m_condition.wakeAll();
    qDebug() << "数据存储线程：停止记录";
}

void DataStorageThread::addDataToQueue(const SensorData &data)
{
    QMutexLocker locker(&m_mutex);
    if (m_recording) {
        m_dataQueue.enqueue(data);
        m_condition.wakeAll();

        // 限制队列大小，避免内存过度占用
        if (m_dataQueue.size() > 1000) {
            m_dataQueue.dequeue(); // 移除最旧的数据
            qDebug() << "数据存储线程：数据队列已满，移除旧数据";
        }
    }
}

// 新增：添加传输记录到队列
void DataStorageThread::addTransmissionRecord(FlightCommand cmd)
{
    QMutexLocker locker(&m_mutex);
    if (m_recording) {
        TransmissionRecord record;
        record.timestamp = QDateTime::currentMSecsSinceEpoch();
        record.command = cmd;
        record.systemTime = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss.zzz");

        // 设置指令名称
        switch (cmd) {
            case CMD_START:  record.commandName = "启动"; break;
            case CMD_STOP:   record.commandName = "停机"; break;
            case CMD_IDLE:   record.commandName = "怠速"; break;
            case CMD_FLIGHT: record.commandName = "飞行"; break;
            default:         record.commandName = "未知"; break;
        }

        m_transmissionQueue.enqueue(record);
        m_condition.wakeAll();

        // 限制传输队列大小
        if (m_transmissionQueue.size() > 500) {
            m_transmissionQueue.dequeue();
            qDebug() << "数据存储线程：传输队列已满，移除旧记录";
        }

        qDebug() << "数据存储线程：添加传输记录 -" << record.commandName << "时间:" << record.systemTime;
    }
}

void DataStorageThread::run()
{
    qDebug() << "数据存储线程启动 - 线程ID:" << QThread::currentThreadId();

    while (m_running) {
        QMutexLocker locker(&m_mutex);

        // 等待数据或状态变化
        if (m_dataQueue.isEmpty() && m_transmissionQueue.isEmpty() && m_running) {
            m_condition.wait(&m_mutex, 1000); // 最多等待1秒
        }

        // 处理记录状态变化
        if (m_recording && !m_csvFile) {
            openCSVFile();
        } else if (!m_recording && m_csvFile) {
            closeCSVFile();
        }

        // 处理数据队列
        processDataQueue();

        // 处理传输记录队列
        processTransmissionQueue();

        // 自动保存检查
        autoSaveCheck();
    }

    // 线程结束前清理资源
    closeCSVFile();
    qDebug() << "数据存储线程结束 - 线程ID:" << QThread::currentThreadId();
}

void DataStorageThread::processDataQueue()
{
    // 批量处理数据，提高效率
    int processedCount = 0;
    const int maxBatchSize = 50;

    // 记录处理开始时间，用于性能监控
    QElapsedTimer timer;
    timer.start();

    while (!m_dataQueue.isEmpty() && processedCount < maxBatchSize) {
        SensorData data = m_dataQueue.dequeue();
        writeDataToCSV(data);
        processedCount++;
    }

    // 如果处理了数据，更新待写入计数
    if (processedCount > 0) {
        m_pendingWrites += processedCount;
        qint64 elapsed = timer.elapsed();
        qDebug() << "数据存储线程：批量处理了" << processedCount << "条传感器数据，耗时" << elapsed << "ms，队列剩余" << m_dataQueue.size() << "条";

        // 性能警告
        if (elapsed > 100) {
            qDebug() << "警告：传感器数据存储处理耗时过长，可能影响性能";
        }
    }
}

// 处理传输记录队列（新增）
void DataStorageThread::processTransmissionQueue()
{
    int processedCount = 0;
    const int maxBatchSize = 20; // 传输记录批量处理数量较少

    QElapsedTimer timer;
    timer.start();

    while (!m_transmissionQueue.isEmpty() && processedCount < maxBatchSize) {
        TransmissionRecord record = m_transmissionQueue.dequeue();
        writeTransmissionToCSV(record);
        processedCount++;
    }

    if (processedCount > 0) {
        m_pendingWrites += processedCount;
        qint64 elapsed = timer.elapsed();
        qDebug() << "数据存储线程：批量处理了" << processedCount << "条传输记录，耗时" << elapsed << "ms，队列剩余" << m_transmissionQueue.size() << "条";
    }
}

void DataStorageThread::writeDataToCSV(const SensorData &data)
{
    if (!m_csvStream) return;

    QString currentTime = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss.zzz");

    // 获取当前飞行指令名称
    QString currentCommandName;
    switch (data.currentCommand) {
        case CMD_START:  currentCommandName = "启动"; break;
        case CMD_STOP:   currentCommandName = "停机"; break;
        case CMD_IDLE:   currentCommandName = "怠速"; break;
        case CMD_FLIGHT: currentCommandName = "飞行"; break;
        default:         currentCommandName = "未知"; break;
    }

    *m_csvStream << data.timestamp << ","
                 << currentTime << ","
                 << "传感器数据" << ","
                 << data.engineRPM << ","
                 << data.throttlePos << ","
                 << (data.cylinderTemp / 10.0) << ","
                 << (data.exhaustTemp / 10.0) << ","
                 << (data.rotorTemp / 10.0) << ","
                 << (data.intakeTemp / 10.0) << ","
                 << (data.fuelPressure / 10.0) << ","
                 << (data.intakePressure / 10.0) << ","
                 << currentCommandName << "\n";
}

// 写入传输记录到CSV（新增）
void DataStorageThread::writeTransmissionToCSV(const TransmissionRecord &record)
{
    if (!m_csvStream) return;

    *m_csvStream << record.timestamp << ","
                 << record.systemTime << ","
                 << "传输记录" << ","
                 << "0" << ","  // 转速
                 << "0" << ","  // 节气门位置
                 << "0" << ","  // 缸温
                 << "0" << ","  // 排温
                 << "0" << ","  // 转子温度
                 << "0" << ","  // 进气温度
                 << "0" << ","  // 燃油压力
                 << "0" << ","  // 进气压力
                 << record.commandName << "\n";
}

void DataStorageThread::openCSVFile()
{
    // 创建result目录
    QDir dir;
    if (!dir.exists("result")) {
        dir.mkpath("result");
    }

    m_csvFile = new QFile(m_fileName);
    if (m_csvFile->open(QIODevice::WriteOnly | QIODevice::Text)) {
        m_csvStream = new QTextStream(m_csvFile);

        // 写入CSV头部（包含新的列）
        *m_csvStream << "时间戳,系统时间,记录类型,转速(RPM),节气门位置(%),缸温(°C),排温(°C),转子温度(°C),进气温度(°C),燃油压力(kPa),进气压力(kPa),飞行指令\n";
        m_csvStream->flush();

        emit recordingStarted(m_fileName);
        qDebug() << "数据存储线程：CSV文件打开成功" << m_fileName;
    } else {
        emit recordingError(QString("无法创建CSV文件: %1").arg(m_fileName));
        qDebug() << "数据存储线程：CSV文件打开失败" << m_fileName;
        delete m_csvFile;
        m_csvFile = nullptr;
    }
}

void DataStorageThread::closeCSVFile()
{
    if (m_csvStream) {
        delete m_csvStream;
        m_csvStream = nullptr;
    }

    if (m_csvFile) {
        m_csvFile->close();
        delete m_csvFile;
        m_csvFile = nullptr;
        emit recordingStopped();
        qDebug() << "数据存储线程：CSV文件已关闭";
    }
}

// 自动保存检查（新增）
void DataStorageThread::autoSaveCheck()
{
    // 检查是否需要自动保存
    if (m_csvStream && m_pendingWrites > 0) {
        qint64 elapsed = m_autoSaveTimer.elapsed();

        // 满足以下条件之一时进行自动保存：
        // 1. 超过自动保存间隔时间
        // 2. 待写入记录数超过100条
        if (elapsed >= m_autoSaveInterval || m_pendingWrites >= 100) {
            m_csvStream->flush();

            qDebug() << "数据存储线程：自动保存触发 - 待写入记录数:" << m_pendingWrites
                     << "，距离上次保存:" << elapsed << "ms";

            // 重置计数器和定时器
            m_pendingWrites = 0;
            m_autoSaveTimer.restart();
        }
    }
}

// DataCollectionThread 实现 - 线程安全优化版本
DataCollectionThread::DataCollectionThread(QObject *parent)
    : QThread(parent), m_running(0), m_totalFramesProcessed(0), m_totalBytesReceived(0)
{
    qDebug() << "数据采集线程对象创建 - 主线程ID:" << QThread::currentThreadId();
    m_performanceTimer.start();
}

DataCollectionThread::~DataCollectionThread()
{
    qDebug() << "数据采集线程析构开始...";

    // 确保线程正确停止
    if (isRunning()) {
        qDebug() << "数据采集线程：强制停止运行中的线程";
        m_running = false;
        if (!wait(3000)) { // 等待最多3秒
            qDebug() << "警告：数据采集线程未能在3秒内正常结束，强制终止";
            terminate();
            wait(1000); // 再等待1秒确保终止
        }
    }

    qDebug() << "数据采集线程对象销毁完成";
}



void DataCollectionThread::startCollection()
{
    if (m_running.loadAcquire() == 0) {
        m_running.storeRelease(1);
        if (!isRunning()) {
            start();
            qDebug() << "数据采集线程：启动线程 - 使用原子操作确保线程安全 - 线程ID:" << QThread::currentThreadId();
        } else {
            qDebug() << "数据采集线程：线程已在运行";
        }
    }
}

void DataCollectionThread::stopCollection()
{
    qDebug() << "数据采集线程：开始停止流程 - 使用原子操作设置停止标志";

    m_running.storeRelease(0); // 原子操作设置停止标志

    if (isRunning()) {
        // 使用更安全的线程终止方式
        if (!wait(3000)) { // 等待最多3秒
            qDebug() << "警告：数据采集线程未能在3秒内正常结束，强制终止";
            terminate();
            wait(1000); // 再等待1秒确保终止
        } else {
            qDebug() << "数据采集线程：正常结束";
        }
    }
}

void DataCollectionThread::run()
{
    qDebug() << "数据采集线程启动 - 线程ID:" << QThread::currentThreadId();

    QByteArray dataBuffer; // 数据缓冲区，处理不完整的数据帧
    int consecutiveErrors = 0; // 连续错误计数
    const int maxConsecutiveErrors = 10; // 最大连续错误数

    // 性能监控变量
    QElapsedTimer performanceTimer;
    performanceTimer.start();
    int totalFramesProcessed = 0;
    int totalBytesReceived = 0;

    while (m_running.loadAcquire() != 0) {
        // 检查线程是否应该停止（使用原子操作）
        if (m_running.loadAcquire() == 0) break;

        // 使用串口管理器检查连接状态
        if (!SerialPortManager::instance().isConnected()) {
            msleep(100); // 串口未连接时减少CPU占用
            continue;
        }

        try {
            // 优化的数据接收逻辑：先检查可用数据，减少阻塞时间
            bool hasData = SerialPortManager::instance().hasDataAvailable();
            if (!hasData) {
                // 只在没有数据时才等待，且大幅减少等待时间
                hasData = SerialPortManager::instance().waitForData(10); // 从50ms减少到10ms
            }

            if (hasData) {
                QByteArray newData = SerialPortManager::instance().readData();
                if (!newData.isEmpty()) {
                    dataBuffer.append(newData);
                    totalBytesReceived += newData.size();
                    m_totalBytesReceived.fetchAndAddRelaxed(newData.size());

                    // 发送原始数据信号（减少调试输出频率）
                    emit rawDataReceived(newData);

                    // 解析数据帧 - 处理缓冲区中的完整帧
                    int framesProcessed = processDataBuffer(dataBuffer);
                    totalFramesProcessed += framesProcessed;
                    m_totalFramesProcessed.fetchAndAddRelaxed(framesProcessed);

                    // 重置错误计数
                    consecutiveErrors = 0;

                    // 增强的性能统计和线程健康监控
                    if (totalFramesProcessed > 0 && totalFramesProcessed % 100 == 0) {
                        qint64 elapsed = performanceTimer.elapsed();
                        double frameRate = (totalFramesProcessed * 1000.0) / elapsed;
                        double dataRate = (totalBytesReceived * 1000.0) / elapsed;

                        qDebug() << "=== 数据采集线程性能报告 ===";
                        qDebug() << "线程ID:" << QThread::currentThreadId();
                        qDebug() << "运行时间:" << elapsed << "毫秒";
                        qDebug() << "处理帧数:" << totalFramesProcessed << "帧";
                        qDebug() << "接收字节数:" << totalBytesReceived << "字节";
                        qDebug() << "帧处理速率:" << QString::number(frameRate, 'f', 2) << "帧/秒";
                        qDebug() << "数据接收速率:" << QString::number(dataRate, 'f', 2) << "字节/秒";
                        qDebug() << "连续错误计数:" << consecutiveErrors;
                        qDebug() << "缓冲区大小:" << dataBuffer.size() << "字节";
                        qDebug() << "串口连接状态:" << (SerialPortManager::instance().isConnected() ? "已连接" : "未连接");
                        qDebug() << "可用数据字节数:" << SerialPortManager::instance().bytesAvailable();
                        qDebug() << "========================";
                    }
                }
            }
        } catch (const std::exception &e) {
            qDebug() << "数据采集线程异常:" << e.what();
            consecutiveErrors++;
            if (consecutiveErrors >= maxConsecutiveErrors) {
                qDebug() << "数据采集线程：连续错误过多，暂停1秒";
                msleep(1000);
                consecutiveErrors = 0;
            }
        }

        // 限制数据缓冲区大小，避免内存过度占用
        if (dataBuffer.size() > 10240) { // 10KB限制
            qDebug() << "数据采集线程：缓冲区过大，清除旧数据";
            dataBuffer = dataBuffer.right(1024); // 保留最后1KB
        }

        // 进一步减少CPU占用，从20ms减少到5ms，提高响应性
        msleep(5);
    }

    qDebug() << "数据采集线程结束 - 线程ID:" << QThread::currentThreadId();
}

// 处理数据缓冲区，查找并解析ECU→GS数据帧（17字节）- 性能优化版本
int DataCollectionThread::processDataBuffer(QByteArray &buffer)
{
    int framesProcessed = 0;
    const int frameSize = sizeof(ECUToGSFrame); // 17字节

    // 减少调试输出频率，仅在缓冲区较大时输出
    static int debugCounter = 0;
    bool shouldDebug = (++debugCounter % 50 == 0) || buffer.size() > 1000;

    if (shouldDebug) {
        qDebug() << "数据采集线程：处理数据缓冲区，当前缓冲区大小" << buffer.size() << "字节 - 线程ID:" << QThread::currentThreadId();
    }

    while (buffer.size() >= frameSize) {
        // 优化的同步字节查找：使用更高效的方法
        int syncIndex = buffer.indexOf(QByteArray("\x7F\x7F", 2));

        if (syncIndex == -1) {
            // 没有找到同步字节，清空缓冲区
            if (shouldDebug) {
                qDebug() << "数据采集线程：未找到ECU同步字节，清空缓冲区";
            }
            buffer.clear();
            break;
        }

        // 移除同步字节之前的无效数据
        if (syncIndex > 0) {
            buffer = buffer.mid(syncIndex);
            if (shouldDebug) {
                qDebug() << "数据采集线程：移除" << syncIndex << "字节无效数据，剩余" << buffer.size() << "字节";
            }
        }

        // 检查是否有完整的ECU数据帧
        if (buffer.size() < frameSize) {
            if (shouldDebug) {
                qDebug() << "数据采集线程：数据不足，需要" << frameSize << "字节，当前" << buffer.size() << "字节";
            }
            break;
        }

        // 提取ECU数据帧
        ECUToGSFrame ecuFrame;
        memcpy(&ecuFrame, buffer.constData(), frameSize);

        // 验证ECU数据帧
        if (validateECUFrame(ecuFrame)) {
            // 解析ECU数据帧为传感器数据
            SensorData sensorData = parseECUFrame(ecuFrame);

            // 发送解析后的传感器数据
            emit dataReceived(sensorData);
            framesProcessed++;

            // 移除已处理的完整帧
            buffer = buffer.mid(frameSize);
        } else {
            // 帧验证失败，移除第一个字节继续查找
            buffer = buffer.mid(1);
            if (shouldDebug) {
                qDebug() << "数据采集线程：ECU数据帧验证失败，移除1字节继续查找";
            }
        }
    }

    if (shouldDebug || framesProcessed > 0) {
        qDebug() << "数据采集线程：本次处理完成，共处理" << framesProcessed << "个有效帧 - 线程ID:" << QThread::currentThreadId();
    }
    return framesProcessed;
}

// 计算校验和 - 使用数据之和的低8位（符合实际协议规范）- 性能优化版本
quint8 DataCollectionThread::calculateChecksum(const quint8 *data, int length)
{
    quint16 sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    // 移除频繁的调试输出以提高性能
    return static_cast<quint8>(sum & 0xFF); // 返回低8位
}

// 验证ECU→GS数据帧（17字节）- 性能优化版本
bool DataCollectionThread::validateECUFrame(const ECUToGSFrame &frame)
{
    // 验证同步字节
    if (frame.sync1 != 0x7F || frame.sync2 != 0x7F) {
        // 减少调试输出频率
        static int syncErrorCount = 0;
        if (++syncErrorCount % 100 == 0) {
            qDebug() << "数据采集线程：同步字节验证失败，期望0x7F 0x7F，实际"
                     << QString::number(frame.sync1, 16) << QString::number(frame.sync2, 16)
                     << "（已发生" << syncErrorCount << "次）";
        }
        return false;
    }

    // 验证结束标记
    if (frame.endMarker1 != 0x0D || frame.endMarker2 != 0x0A) {
        // 减少调试输出频率
        static int endMarkerErrorCount = 0;
        if (++endMarkerErrorCount % 100 == 0) {
            qDebug() << "数据采集线程：结束标记验证失败，期望0x0D 0x0A，实际"
                     << QString::number(frame.endMarker1, 16) << QString::number(frame.endMarker2, 16)
                     << "（已发生" << endMarkerErrorCount << "次）";
        }
        return false;
    }

    // 计算并验证校验和（0~12字节的和）
    quint8 calculatedChecksum = calculateChecksum(
        reinterpret_cast<const quint8*>(&frame), 13
    );

    if (calculatedChecksum != frame.checksum) {
        // 减少调试输出频率
        static int checksumErrorCount = 0;
        if (++checksumErrorCount % 100 == 0) {
            qDebug() << "数据采集线程：校验和验证失败，期望" << QString::number(frame.checksum, 16)
                     << "，计算得到" << QString::number(calculatedChecksum, 16)
                     << "（已发生" << checksumErrorCount << "次）";
        }
        return false;
    }

    // 减少成功验证的调试输出频率
    static int successCount = 0;
    if (++successCount % 1000 == 0) {
        qDebug() << "数据采集线程：ECU数据帧验证成功（已成功" << successCount << "次）- 线程ID:" << QThread::currentThreadId();
    }
    return true;
}

// 解析ECU数据帧为传感器数据结构 - 性能优化版本
SensorData DataCollectionThread::parseECUFrame(const ECUToGSFrame &frame)
{
    SensorData data;

    // 解析转速（16位，低字节在前）
    data.engineRPM = static_cast<quint16>(frame.rpmLow) | (static_cast<quint16>(frame.rpmHigh) << 8);

    // 解析节气门开度（16位，低字节在前）
    data.throttlePos = static_cast<quint16>(frame.throttleLow) | (static_cast<quint16>(frame.throttleHigh) << 8);

    // 解析温度数据（需要根据协议规范进行转换）
    data.cylinderTemp = static_cast<qint16>(frame.cylinderTemp) + 40; // 缸温：实际值 = 接收值 + 40
    data.exhaustTemp = static_cast<qint16>(frame.exhaustTemp) / 5;    // 排温：实际值 = 接收值 / 5
    data.rotorTemp = static_cast<qint16>(frame.rotorTemp) + 40;       // 转子温度：实际值 = 接收值 + 40
    data.intakeTemp = static_cast<qint16>(frame.intakeTemp) + 40;     // 进气温度：实际值 = 接收值 + 40

    // 解析压力数据
    data.fuelPressure = static_cast<quint16>(frame.fuelPressureLow) | (static_cast<quint16>(frame.fuelPressureHigh) << 8);
    data.intakePressure = static_cast<quint16>(frame.intakePressure);

    // 解析飞行指令
    data.currentCommand = static_cast<FlightCommand>(frame.flightCommand);

    // 设置时间戳
    data.timestamp = QDateTime::currentMSecsSinceEpoch();

    // 减少调试输出频率以提高性能
    static int parseCount = 0;
    if (++parseCount % 500 == 0) {
        qDebug() << "数据采集线程：解析ECU数据帧完成（已解析" << parseCount << "帧）- 转速:" << data.engineRPM
                 << "RPM，节气门:" << data.throttlePos << "%，缸温:" << data.cylinderTemp
                 << "°C，排温:" << data.exhaustTemp << "°C - 线程ID:" << QThread::currentThreadId();
    }

    return data;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_serialPort(nullptr)
    , m_isCollecting(false)
    , m_isTransmitting(false) // 初始化传输状态
    , m_autoStopTransmission(false) // 初始化自动停止标志
    , m_manualTransmissionMode(false) // 初始化手动传输模式
    , m_pendingCommand(CMD_STOP) // 初始化待发送指令
    , m_commandTransmissionActive(false) // 初始化指令传输状态
    , m_dataThread(nullptr)
    , m_storageThread(nullptr)
    , m_currentFlightCommand(CMD_STOP) // 初始状态为停机
    , m_isReceivingData(false) // 初始化通信状态
    , m_startTime(QDateTime::currentMSecsSinceEpoch()) // 初始化时间基准
{
    ui->setupUi(this);

    // 设置窗口标题
    setWindowTitle("LORA地面控制站 - Ground Control Station");

    // 初始化组件
    setupUI();
    setupSerialPort();
    setupPlots();
    setupStatusLEDs();

    // 创建数据采集线程（ECU→GS数据接收）
    m_dataThread = new DataCollectionThread(this);
    // 使用队列连接确保线程安全
    connect(m_dataThread, &DataCollectionThread::dataReceived,
            this, &MainWindow::onDataReceived, Qt::QueuedConnection);
    connect(m_dataThread, &DataCollectionThread::rawDataReceived,
            this, &MainWindow::onRawDataReceived, Qt::QueuedConnection);
    connect(m_dataThread, &DataCollectionThread::communicationStatusChanged,
            this, &MainWindow::onCommunicationStatusChanged, Qt::QueuedConnection);

    // 创建数据传输线程（GS→ECU指令发送）
    m_transmissionThread = new DataTransmissionThread(this);
    // 使用队列连接确保线程安全
    connect(m_transmissionThread, &DataTransmissionThread::commandSent,
            this, [this](FlightCommand cmd) {
                qDebug() << "地面控制站：指令发送确认 - " << QString::number(static_cast<int>(cmd), 16);
                // 实时更新飞行状态指示灯，确保与实际发送的指令同步
                activateFlightLED(cmd);
                // 更新传输记录
                updateTransmissionRecord(cmd);
                // 传输闪烁指示
                blinkTransmissionLED();
                // 添加传输记录到存储线程
                if (m_storageThread) {
                    m_storageThread->addTransmissionRecord(cmd);
                }
                qDebug() << "地面控制站：飞行状态指示灯已同步更新为实际发送指令";
            }, Qt::QueuedConnection);
    connect(m_transmissionThread, &DataTransmissionThread::transmissionError,
            this, [this](const QString &error) {
                qDebug() << "地面控制站：传输错误 - " << error;
                addToHistory(QString("传输错误: %1").arg(error));
            }, Qt::QueuedConnection);

    // 创建数据存储线程
    m_storageThread = new DataStorageThread(this);
    // 连接存储线程的信号
    connect(m_storageThread, &DataStorageThread::recordingStarted,
            this, &MainWindow::onRecordingStarted, Qt::QueuedConnection);
    connect(m_storageThread, &DataStorageThread::recordingStopped,
            this, &MainWindow::onRecordingStopped, Qt::QueuedConnection);
    connect(m_storageThread, &DataStorageThread::recordingError,
            this, &MainWindow::onRecordingError, Qt::QueuedConnection);

    // 创建绘图更新定时器
    m_plotUpdateTimer = new QTimer(this);
    connect(m_plotUpdateTimer, &QTimer::timeout, this, &MainWindow::updatePlots);
    m_plotUpdateTimer->setInterval(200); // 200ms更新间隔，减少UI负载

    // 创建线程健康监控定时器
    m_threadMonitorTimer = new QTimer(this);
    connect(m_threadMonitorTimer, &QTimer::timeout, this, &MainWindow::monitorThreadHealth);
    m_threadMonitorTimer->setInterval(5000); // 每5秒检查一次线程健康状态
    m_threadMonitorTimer->start();

    // 设置窗口为全屏模式
    showMaximized();

    qDebug() << "地面控制站初始化完成";
    qDebug() << "窗口尺寸:" << size();
}

MainWindow::~MainWindow()
{
    qDebug() << "开始关闭地面控制站...";

    // 停止数据采集线程
    if (m_dataThread) {
        qDebug() << "停止数据采集线程...";
        m_dataThread->stopCollection();
        // 不在这里删除，让Qt的父子关系处理
    }

    // 停止数据传输线程
    if (m_transmissionThread) {
        qDebug() << "停止数据传输线程...";
        m_transmissionThread->stopTransmission();
        // 不在这里删除，让Qt的父子关系处理
    }

    // 停止数据存储线程
    if (m_storageThread) {
        qDebug() << "停止数据存储线程...";
        m_storageThread->stopRecording();
        // 等待线程结束，但设置超时避免无限等待
        if (!m_storageThread->wait(3000)) {
            qDebug() << "警告：数据存储线程未能在3秒内正常结束";
            m_storageThread->terminate();
            m_storageThread->wait(1000);
        }
    }

    // 关闭串口
    if (m_serialPort && m_serialPort->isOpen()) {
        qDebug() << "关闭串口连接...";
        m_serialPort->close();
    }

    delete ui;
    qDebug() << "地面控制站已关闭";
}

void MainWindow::setupUI()
{
    // 创建中央窗口部件
    QWidget *centralWidget = new QWidget(this);
    setCentralWidget(centralWidget);

    // 主布局
    QVBoxLayout *mainLayout = new QVBoxLayout(centralWidget);

    // 顶部控制区域 - 修复布局，适应新增的LED组件和传输记录
    QWidget *topControlWidget = new QWidget(this);
    topControlWidget->setMinimumHeight(280); // 进一步增加最小高度以适应所有新增组件
    topControlWidget->setMaximumHeight(330); // 进一步增加最大高度避免重叠
    QVBoxLayout *topControlLayout = new QVBoxLayout(topControlWidget);
    topControlLayout->setSpacing(8); // 增加间距避免重叠
    topControlLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    // 串口连接区域 - 修复布局
    QGroupBox *serialGroup = new QGroupBox("串口连接", this);
    serialGroup->setMinimumHeight(60); // 设置最小高度
    serialGroup->setMaximumHeight(80); // 增加最大高度
    QHBoxLayout *serialLayout = new QHBoxLayout(serialGroup);
    serialLayout->setSpacing(8); // 增加间距
    serialLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    serialLayout->addWidget(new QLabel("串口:", this));
    m_portComboBox = new QComboBox(this);
    m_portComboBox->setMaximumWidth(120); // 减少宽度
    serialLayout->addWidget(m_portComboBox);

    m_connectButton = new QPushButton("连接", this);
    m_connectButton->setMaximumWidth(60); // 减少按钮宽度
    serialLayout->addWidget(m_connectButton);

    m_connectionStatus = new QLabel("未连接", this);
    m_connectionStatus->setStyleSheet("color: red;");
    serialLayout->addWidget(m_connectionStatus);

    serialLayout->addStretch();
    topControlLayout->addWidget(serialGroup);

    // 发送状态指示灯区域
    QGroupBox *sendStatusLEDGroup = new QGroupBox("发送状态指示", this);
    sendStatusLEDGroup->setMinimumHeight(60);
    sendStatusLEDGroup->setMaximumHeight(80);
    QHBoxLayout *sendStatusLEDLayout = new QHBoxLayout(sendStatusLEDGroup);
    sendStatusLEDLayout->setSpacing(15);
    sendStatusLEDLayout->setContentsMargins(10, 10, 10, 10);

    // 创建发送状态指示灯
    m_takeoffLED = new QLabel(this);
    m_landLED = new QLabel(this);
    m_hoverLED = new QLabel(this);
    m_returnLED = new QLabel(this);
    m_commStatusLED = new QLabel(this);

    // 添加发送指示灯和标签
    sendStatusLEDLayout->addWidget(new QLabel("发送-启动:", this));
    sendStatusLEDLayout->addWidget(m_takeoffLED);
    sendStatusLEDLayout->addWidget(new QLabel("停机:", this));
    sendStatusLEDLayout->addWidget(m_landLED);
    sendStatusLEDLayout->addWidget(new QLabel("怠速:", this));
    sendStatusLEDLayout->addWidget(m_hoverLED);
    sendStatusLEDLayout->addWidget(new QLabel("飞行:", this));
    sendStatusLEDLayout->addWidget(m_returnLED);
    sendStatusLEDLayout->addWidget(new QLabel("通信:", this));
    sendStatusLEDLayout->addWidget(m_commStatusLED);
    sendStatusLEDLayout->addStretch();

    topControlLayout->addWidget(sendStatusLEDGroup);

    // 接收状态指示灯区域（新增）
    QGroupBox *rxStatusLEDGroup = new QGroupBox("接收状态指示", this);
    rxStatusLEDGroup->setMinimumHeight(60);
    rxStatusLEDGroup->setMaximumHeight(80);
    QHBoxLayout *rxStatusLEDLayout = new QHBoxLayout(rxStatusLEDGroup);
    rxStatusLEDLayout->setSpacing(15);
    rxStatusLEDLayout->setContentsMargins(10, 10, 10, 10);

    // 创建接收状态指示灯
    m_rxTakeoffLED = new QLabel(this);
    m_rxLandLED = new QLabel(this);
    m_rxHoverLED = new QLabel(this);
    m_rxReturnLED = new QLabel(this);
    m_rxDataLED = new QLabel(this);

    // 添加接收指示灯和标签
    rxStatusLEDLayout->addWidget(new QLabel("接收-启动:", this));
    rxStatusLEDLayout->addWidget(m_rxTakeoffLED);
    rxStatusLEDLayout->addWidget(new QLabel("停机:", this));
    rxStatusLEDLayout->addWidget(m_rxLandLED);
    rxStatusLEDLayout->addWidget(new QLabel("怠速:", this));
    rxStatusLEDLayout->addWidget(m_rxHoverLED);
    rxStatusLEDLayout->addWidget(new QLabel("飞行:", this));
    rxStatusLEDLayout->addWidget(m_rxReturnLED);
    rxStatusLEDLayout->addWidget(new QLabel("数据接收:", this));
    rxStatusLEDLayout->addWidget(m_rxDataLED);
    rxStatusLEDLayout->addStretch();

    topControlLayout->addWidget(rxStatusLEDGroup);

    // 传输记录标签区域（新增）
    QGroupBox *recordGroup = new QGroupBox("传输记录", this);
    recordGroup->setMinimumHeight(50);
    recordGroup->setMaximumHeight(70);
    QVBoxLayout *recordLayout = new QVBoxLayout(recordGroup);
    recordLayout->setSpacing(5);
    recordLayout->setContentsMargins(10, 5, 10, 5);

    m_lastTransmissionLabel = new QLabel("最后发送: 无", this);
    m_lastTransmissionLabel->setStyleSheet("font-size: 9pt; color: #0066CC;");
    m_lastReceivedLabel = new QLabel("最后接收: 无", this);
    m_lastReceivedLabel->setStyleSheet("font-size: 9pt; color: #009900;");

    recordLayout->addWidget(m_lastTransmissionLabel);
    recordLayout->addWidget(m_lastReceivedLabel);

    topControlLayout->addWidget(recordGroup);

    // 飞行指令和数据采集控制区域 - 合并到一行
    QHBoxLayout *controlRowLayout = new QHBoxLayout();

    // 飞行指令区域
    QGroupBox *commandGroup = new QGroupBox("飞行指令", this);
    commandGroup->setMinimumHeight(60); // 设置最小高度
    commandGroup->setMaximumHeight(80); // 增加最大高度
    QHBoxLayout *commandLayout = new QHBoxLayout(commandGroup);
    commandLayout->setSpacing(8); // 增加间距
    commandLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    m_takeoffButton = new QPushButton("启动", this);    // CMD_START = 0x04
    m_landButton = new QPushButton("停机", this);       // CMD_STOP = 0x00
    m_hoverButton = new QPushButton("怠速", this);      // CMD_IDLE = 0x05
    m_returnButton = new QPushButton("飞行", this);     // CMD_FLIGHT = 0x08

    // 设置按钮尺寸
    m_takeoffButton->setMinimumWidth(70);
    m_takeoffButton->setMaximumWidth(90);
    m_landButton->setMinimumWidth(70);
    m_landButton->setMaximumWidth(90);
    m_hoverButton->setMinimumWidth(70);
    m_hoverButton->setMaximumWidth(90);
    m_returnButton->setMinimumWidth(70);
    m_returnButton->setMaximumWidth(90);

    commandLayout->addWidget(m_takeoffButton);
    commandLayout->addWidget(m_landButton);
    commandLayout->addWidget(m_hoverButton);
    commandLayout->addWidget(m_returnButton);
    commandLayout->addStretch();

    // 数据采集控制区域
    QGroupBox *dataGroup = new QGroupBox("数据采集控制", this);
    dataGroup->setMinimumHeight(60); // 设置最小高度
    dataGroup->setMaximumHeight(80); // 增加最大高度
    QHBoxLayout *dataLayout = new QHBoxLayout(dataGroup);
    dataLayout->setSpacing(8); // 增加间距
    dataLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    m_dataCollectionButton = new QPushButton("开始采集", this);
    m_dataCollectionButton->setCheckable(true);
    m_dataCollectionButton->setMinimumWidth(90);
    m_dataCollectionButton->setMaximumWidth(120);
    dataLayout->addWidget(m_dataCollectionButton);

    m_flightStatus = new QLabel("状态: 待机", this);
    dataLayout->addWidget(m_flightStatus);
    dataLayout->addStretch();

    // 将两个组添加到水平布局
    controlRowLayout->addWidget(commandGroup, 1); // 给飞行指令更多空间
    controlRowLayout->addWidget(dataGroup, 1); // 给数据采集控制相同空间

    topControlLayout->addLayout(controlRowLayout);
    mainLayout->addWidget(topControlWidget);

    // 图表区域 - 占用主要空间
    QGroupBox *plotGroup = new QGroupBox("实时数据图表", this);
    plotGroup->setMinimumHeight(400); // 减少最小高度避免挤压其他控件
    QGridLayout *plotLayout = new QGridLayout(plotGroup);
    plotLayout->setSpacing(12); // 增加图表间距
    plotLayout->setContentsMargins(15, 15, 15, 15); // 增加边距

    // 创建四个图表
    m_rpmPlot = new QCustomPlot(this);
    m_throttlePlot = new QCustomPlot(this);
    m_temperaturePlot = new QCustomPlot(this);
    m_pressurePlot = new QCustomPlot(this);

    // 设置图表最小尺寸
    m_rpmPlot->setMinimumSize(350, 200);
    m_throttlePlot->setMinimumSize(350, 200);
    m_temperaturePlot->setMinimumSize(350, 200);
    m_pressurePlot->setMinimumSize(350, 200);

    plotLayout->addWidget(m_rpmPlot, 0, 0);
    plotLayout->addWidget(m_throttlePlot, 0, 1);
    plotLayout->addWidget(m_temperaturePlot, 1, 0);
    plotLayout->addWidget(m_pressurePlot, 1, 1);

    // 设置列和行的拉伸因子，使图表均匀分布
    plotLayout->setColumnStretch(0, 1);
    plotLayout->setColumnStretch(1, 1);
    plotLayout->setRowStretch(0, 1);
    plotLayout->setRowStretch(1, 1);

    mainLayout->addWidget(plotGroup, 3); // 给图表区域更大的拉伸因子

    // 历史数据显示区域 - 修复布局
    QGroupBox *historyGroup = new QGroupBox("数据历史", this);
    historyGroup->setMinimumHeight(120); // 设置最小高度
    historyGroup->setMaximumHeight(150); // 增加最大高度
    QVBoxLayout *historyLayout = new QVBoxLayout(historyGroup);
    historyLayout->setSpacing(5); // 增加间距
    historyLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    m_dataHistory = new QTextEdit(this);
    m_dataHistory->setMinimumHeight(80); // 设置最小高度
    m_dataHistory->setMaximumHeight(110); // 增加最大高度
    m_dataHistory->setReadOnly(true);
    m_dataHistory->setFont(QFont("Consolas", 9)); // 稍微增大字体
    historyLayout->addWidget(m_dataHistory);

    mainLayout->addWidget(historyGroup, 0); // 不给历史区域拉伸因子

    // 连接信号槽
    connect(m_portComboBox, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onSerialPortChanged);
    connect(m_connectButton, &QPushButton::clicked,
            this, &MainWindow::onConnectButtonClicked);
    connect(m_dataCollectionButton, &QPushButton::toggled,
            this, &MainWindow::onDataCollectionToggled);

    // 飞行指令按钮连接
    connect(m_takeoffButton, &QPushButton::clicked, this, &MainWindow::onFlightCommandClicked);
    connect(m_landButton, &QPushButton::clicked, this, &MainWindow::onFlightCommandClicked);
    connect(m_hoverButton, &QPushButton::clicked, this, &MainWindow::onFlightCommandClicked);
    connect(m_returnButton, &QPushButton::clicked, this, &MainWindow::onFlightCommandClicked);

    // 刷新串口列表
    refreshSerialPorts();

    // 调试信息
    qDebug() << "loraGC界面布局设置完成";
    qDebug() << "顶部控制区域高度范围:" << topControlWidget->minimumHeight() << "-" << topControlWidget->maximumHeight();
    qDebug() << "GC状态指示灯功能优化完成:";
    qDebug() << "  通信LED: 显示串口连接和ECU数据接收状态（红/黄/绿表示不同通信状态）";
    qDebug() << "  飞行状态LED: 显示当前发送的飞行指令状态（常亮表示持续状态）";
    qDebug() << "  指示灯逻辑: 移除闪烁和延迟恢复机制，实现状态保持逻辑";
    qDebug() << "  与ECU一致性: 两端指示灯功能和显示逻辑完全一致";
}

void MainWindow::setupSerialPort()
{
    m_serialPort = new QSerialPort(this);

    // 设置默认串口参数
    m_serialPort->setBaudRate(QSerialPort::Baud115200);
    m_serialPort->setDataBits(QSerialPort::Data8);
    m_serialPort->setParity(QSerialPort::NoParity);
    m_serialPort->setStopBits(QSerialPort::OneStop);
    m_serialPort->setFlowControl(QSerialPort::NoFlowControl);

    qDebug() << "串口参数设置完成: 115200-8-N-1";
}

void MainWindow::setupPlots()
{
    // 设置转速图表
    m_rpmPlot->addGraph();
    m_rpmPlot->graph(0)->setPen(QPen(Qt::blue));
    m_rpmPlot->xAxis->setLabel("时间 (s)");
    m_rpmPlot->yAxis->setLabel("转速 (RPM)");
    m_rpmPlot->plotLayout()->insertRow(0);
    m_rpmPlot->plotLayout()->addElement(0, 0, new QCPTextElement(m_rpmPlot, "发动机转速", QFont("sans", 12, QFont::Bold)));

    // 设置节气门图表
    m_throttlePlot->addGraph();
    m_throttlePlot->graph(0)->setPen(QPen(Qt::green));
    m_throttlePlot->xAxis->setLabel("时间 (s)");
    m_throttlePlot->yAxis->setLabel("节气门位置 (%)");
    m_throttlePlot->plotLayout()->insertRow(0);
    m_throttlePlot->plotLayout()->addElement(0, 0, new QCPTextElement(m_throttlePlot, "节气门位置", QFont("sans", 12, QFont::Bold)));

    // 设置温度图表
    m_temperaturePlot->addGraph(); // 缸温
    m_temperaturePlot->addGraph(); // 排温
    m_temperaturePlot->addGraph(); // 转子温度
    m_temperaturePlot->addGraph(); // 进气温度

    m_temperaturePlot->graph(0)->setPen(QPen(Qt::red));
    m_temperaturePlot->graph(1)->setPen(QPen(Qt::darkRed));
    m_temperaturePlot->graph(2)->setPen(QPen(Qt::magenta));
    m_temperaturePlot->graph(3)->setPen(QPen(Qt::cyan));

    m_temperaturePlot->xAxis->setLabel("时间 (s)");
    m_temperaturePlot->yAxis->setLabel("温度 (°C)");
    m_temperaturePlot->plotLayout()->insertRow(0);
    m_temperaturePlot->plotLayout()->addElement(0, 0, new QCPTextElement(m_temperaturePlot, "温度读数", QFont("sans", 12, QFont::Bold)));

    // 添加温度图例
    m_temperaturePlot->legend->setVisible(true);
    m_temperaturePlot->graph(0)->setName("缸温");
    m_temperaturePlot->graph(1)->setName("排温");
    m_temperaturePlot->graph(2)->setName("转子温度");
    m_temperaturePlot->graph(3)->setName("进气温度");

    // 设置压力图表
    m_pressurePlot->addGraph(); // 燃油压力
    m_pressurePlot->addGraph(); // 进气压力

    m_pressurePlot->graph(0)->setPen(QPen(Qt::darkBlue));
    m_pressurePlot->graph(1)->setPen(QPen(Qt::darkGreen));

    m_pressurePlot->xAxis->setLabel("时间 (s)");
    m_pressurePlot->yAxis->setLabel("压力 (kPa)");
    m_pressurePlot->plotLayout()->insertRow(0);
    m_pressurePlot->plotLayout()->addElement(0, 0, new QCPTextElement(m_pressurePlot, "压力读数", QFont("sans", 12, QFont::Bold)));

    // 添加压力图例
    m_pressurePlot->legend->setVisible(true);
    m_pressurePlot->graph(0)->setName("燃油压力");
    m_pressurePlot->graph(1)->setName("进气压力");

    qDebug() << "图表初始化完成";
}

void MainWindow::setupStatusLEDs()
{
    // LED样式定义
    QString ledStyleInactive =
        "QLabel {"
        "    background-color: #404040;"
        "    border: 2px solid #606060;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "}";

    QString ledStyleActive =
        "QLabel {"
        "    background-color: #00FF00;"
        "    border: 2px solid #00AA00;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "    box-shadow: 0 0 10px #00FF00;"
        "}";

    QString commLEDStyleRed =
        "QLabel {"
        "    background-color: #FF0000;"
        "    border: 2px solid #AA0000;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "}";

    // 设置发送LED初始样式
    m_takeoffLED->setStyleSheet(ledStyleInactive);
    m_landLED->setStyleSheet(ledStyleInactive);
    m_hoverLED->setStyleSheet(ledStyleInactive);
    m_returnLED->setStyleSheet(ledStyleInactive);
    m_commStatusLED->setStyleSheet(commLEDStyleRed);

    // 设置接收LED初始样式
    m_rxTakeoffLED->setStyleSheet(ledStyleInactive);
    m_rxLandLED->setStyleSheet(ledStyleInactive);
    m_rxHoverLED->setStyleSheet(ledStyleInactive);
    m_rxReturnLED->setStyleSheet(ledStyleInactive);
    m_rxDataLED->setStyleSheet(ledStyleInactive);

    // 创建发送LED定时器
    m_takeoffLEDTimer = new QTimer(this);
    m_landLEDTimer = new QTimer(this);
    m_hoverLEDTimer = new QTimer(this);
    m_returnLEDTimer = new QTimer(this);

    m_takeoffLEDTimer->setSingleShot(true);
    m_landLEDTimer->setSingleShot(true);
    m_hoverLEDTimer->setSingleShot(true);
    m_returnLEDTimer->setSingleShot(true);

    // 创建接收LED定时器
    m_rxTakeoffLEDTimer = new QTimer(this);
    m_rxLandLEDTimer = new QTimer(this);
    m_rxHoverLEDTimer = new QTimer(this);
    m_rxReturnLEDTimer = new QTimer(this);
    m_rxDataBlinkTimer = new QTimer(this);
    m_transmissionBlinkTimer = new QTimer(this);

    m_rxTakeoffLEDTimer->setSingleShot(true);
    m_rxLandLEDTimer->setSingleShot(true);
    m_rxHoverLEDTimer->setSingleShot(true);
    m_rxReturnLEDTimer->setSingleShot(true);
    m_rxDataBlinkTimer->setSingleShot(true);
    m_transmissionBlinkTimer->setSingleShot(true);

    // 连接发送LED定时器信号
    connect(m_takeoffLEDTimer, &QTimer::timeout, this, &MainWindow::onTakeoffLEDTimeout);
    connect(m_landLEDTimer, &QTimer::timeout, this, &MainWindow::onLandLEDTimeout);
    connect(m_hoverLEDTimer, &QTimer::timeout, this, &MainWindow::onHoverLEDTimeout);
    connect(m_returnLEDTimer, &QTimer::timeout, this, &MainWindow::onReturnLEDTimeout);

    // 连接接收LED定时器信号
    connect(m_rxTakeoffLEDTimer, &QTimer::timeout, this, &MainWindow::onRxTakeoffLEDTimeout);
    connect(m_rxLandLEDTimer, &QTimer::timeout, this, &MainWindow::onRxLandLEDTimeout);
    connect(m_rxHoverLEDTimer, &QTimer::timeout, this, &MainWindow::onRxHoverLEDTimeout);
    connect(m_rxReturnLEDTimer, &QTimer::timeout, this, &MainWindow::onRxReturnLEDTimeout);
    connect(m_rxDataBlinkTimer, &QTimer::timeout, this, &MainWindow::onRxDataBlink);
    connect(m_transmissionBlinkTimer, &QTimer::timeout, this, &MainWindow::onTransmissionBlink);

    qDebug() << "状态指示灯初始化完成";
}

void MainWindow::refreshSerialPorts()
{
    m_portComboBox->clear();

    const auto serialPorts = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &info : serialPorts) {
        m_portComboBox->addItem(info.portName() + " - " + info.description(), info.portName());
        qDebug() << "发现串口:" << info.portName() << info.description();
    }

    if (m_portComboBox->count() == 0) {
        m_portComboBox->addItem("无可用串口");
        m_connectButton->setEnabled(false);
    } else {
        m_connectButton->setEnabled(true);
    }
}

void MainWindow::onSerialPortChanged()
{
    qDebug() << "串口选择改变:" << m_portComboBox->currentData().toString();
}

void MainWindow::onConnectButtonClicked()
{
    // 使用状态互斥锁保护连接状态变更操作
    QMutexLocker stateLock(&m_stateMutex);

    qDebug() << "=== 串口连接状态切换开始 ===";
    qDebug() << "当前线程ID:" << QThread::currentThreadId();
    qDebug() << "串口当前状态:" << (m_serialPort->isOpen() ? "已连接" : "未连接");

    if (!m_serialPort->isOpen()) {
        // 连接串口
        qDebug() << "开始连接串口流程...";

        QString portName = m_portComboBox->currentData().toString();
        if (portName.isEmpty()) {
            qDebug() << "错误: 未选择有效串口";
            addToHistory("错误: 请选择有效的串口");
            return;
        }

        qDebug() << "尝试连接串口:" << portName;
        m_serialPort->setPortName(portName);

        if (m_serialPort->open(QIODevice::ReadWrite)) {
            qDebug() << "串口连接成功，更新UI状态...";

            // UI更新保护
            {
                QMutexLocker uiLock(&m_uiUpdateMutex);
                m_connectButton->setText("断开");
                m_connectionStatus->setText("已连接");
                m_connectionStatus->setStyleSheet("color: green;");
                qDebug() << "UI状态已更新：连接成功";
            }

            // 设置串口管理器的串口对象
            qDebug() << "设置串口管理器...";
            SerialPortManager::instance().setSerialPort(m_serialPort);

            // 更新通信状态指示灯
            qDebug() << "更新通信状态指示灯...";
            updateCommStatusLED(true, false);

            qDebug() << "串口连接成功:" << portName;
            addToHistory(QString("串口连接成功: %1").arg(portName));
        } else {
            qDebug() << "串口连接失败:" << m_serialPort->errorString();
            addToHistory(QString("串口连接失败: %1").arg(m_serialPort->errorString()));
        }
    } else {
        // 断开串口 - 增强版本，确保线程安全清理
        qDebug() << "开始断开串口连接，进行线程安全清理...";

        // 1. 首先停止数据采集和传输，避免线程访问已关闭的串口
        if (m_isCollecting) {
            qDebug() << "断开连接：停止数据采集...";
            m_dataCollectionButton->setChecked(false);
            onDataCollectionToggled();
        }

        // 2. 等待所有线程完全停止
        if (m_dataThread) {
            qDebug() << "断开连接：等待数据采集线程停止...";
            m_dataThread->stopCollection();
            // 给线程一些时间完全停止
            QThread::msleep(100);
        }

        if (m_transmissionThread) {
            qDebug() << "断开连接：等待数据传输线程停止...";
            m_transmissionThread->stopTransmission();
            QThread::msleep(100);
        }

        // 3. 清除串口管理器的串口对象（在关闭串口之前）
        SerialPortManager::instance().setSerialPort(nullptr);

        // 4. 关闭串口
        if (m_serialPort->isOpen()) {
            m_serialPort->close();
        }

        // 5. 更新UI状态
        m_connectButton->setText("连接");
        m_connectionStatus->setText("未连接");
        m_connectionStatus->setStyleSheet("color: red;");

        // 6. 更新通信状态指示灯
        updateCommStatusLED(false, false);

        qDebug() << "串口已安全断开，所有线程已停止";
        addToHistory("串口已安全断开");
    }
}
// 处理飞行指令按钮点击事件（使用新的指令编码）
void MainWindow::onFlightCommandClicked()
{
    QPushButton *button = qobject_cast<QPushButton*>(sender());
    if (!button) return;

    // 检查是否已开始数据采集
    if (!m_isCollecting) {
        qDebug() << "地面控制站：错误，请先开始数据采集";
        addToHistory("错误: 请先点击'开始采集'按钮");
        return;
    }

    FlightCommand cmd;
    QString cmdName;

    if (button == m_takeoffButton) {
        cmd = CMD_START;        // 0x04 - 启动
        cmdName = "启动";
    } else if (button == m_landButton) {
        cmd = CMD_STOP;         // 0x00 - 停机
        cmdName = "停机";
    } else if (button == m_hoverButton) {
        cmd = CMD_IDLE;         // 0x05 - 怠速
        cmdName = "怠速";
    } else if (button == m_returnButton) {
        cmd = CMD_FLIGHT;       // 0x08 - 飞行油门控制
        cmdName = "飞行";
    } else {
        return;
    }

    // 开始手动指令传输
    startManualCommandTransmission(cmd);
    m_flightStatus->setText(QString("状态: 正在发送%1指令...").arg(cmdName));
    addToHistory(QString("[%1] 开始发送%2指令，等待ECU确认").arg(QDateTime::currentDateTime().toString("hh:mm:ss")).arg(cmdName));

    qDebug() << "地面控制站：开始手动发送飞行指令:" << cmdName << "(0x" << QString::number(static_cast<int>(cmd), 16).toUpper() << ")";
}

void MainWindow::onDataCollectionToggled()
{
    // 使用状态互斥锁保护状态变更操作
    QMutexLocker stateLock(&m_stateMutex);

    qDebug() << "=== 数据采集状态切换开始 ===";
    qDebug() << "当前线程ID:" << QThread::currentThreadId();
    qDebug() << "按钮状态:" << (m_dataCollectionButton->isChecked() ? "选中" : "未选中");
    qDebug() << "当前采集状态:" << (m_isCollecting ? "进行中" : "已停止");

    if (m_dataCollectionButton->isChecked()) {
        // 开始数据采集
        qDebug() << "开始数据采集流程...";

        if (!m_serialPort || !m_serialPort->isOpen()) {
            qDebug() << "错误：串口未连接，无法开始数据采集";
            m_dataCollectionButton->setChecked(false);
            addToHistory("错误: 请先连接串口");
            return;
        }

        // 线程安全地更新状态
        m_isCollecting = true;
        qDebug() << "状态已更新：m_isCollecting = true";

        // UI更新保护
        {
            QMutexLocker uiLock(&m_uiUpdateMutex);
            m_dataCollectionButton->setText("停止采集");
            qDebug() << "UI已更新：按钮文本改为'停止采集'";
        }

        // 清除所有图表数据，重新开始
        qDebug() << "清除图表数据并重置时间基准...";
        clearAllPlots();

        // 启动数据采集线程（ECU→GS数据接收）
        qDebug() << "启动数据采集线程...";
        m_dataThread->startCollection();

        // 启动绘图更新定时器
        qDebug() << "启动绘图更新定时器...";
        m_plotUpdateTimer->start();

        // 开始数据记录 - 使用存储线程
        QString fileName = QString("result/sensor_data_%1.csv")
                          .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"));
        qDebug() << "启动数据存储线程，文件名:" << fileName;
        m_storageThread->startRecording(fileName);

        // 不再自动启动传输线程 - 改为手动控制模式
        qDebug() << "数据采集已开始，进入手动传输控制模式，等待用户点击飞行指令按钮 - 主线程ID:" << QThread::currentThreadId();
        addToHistory(QString("[%1] 数据采集已开始，进入手动传输控制模式，点击飞行指令按钮开始发送指令").arg(QDateTime::currentDateTime().toString("hh:mm:ss")));

    } else {
        // 停止数据采集
        qDebug() << "停止数据采集流程...";

        // 线程安全地更新状态
        m_isCollecting = false;
        qDebug() << "状态已更新：m_isCollecting = false";

        // UI更新保护
        {
            QMutexLocker uiLock(&m_uiUpdateMutex);
            m_dataCollectionButton->setText("开始采集");
            qDebug() << "UI已更新：按钮文本改为'开始采集'";
        }

        // 停止手动传输（如果激活）
        if (m_commandTransmissionActive) {
            qDebug() << "停止手动指令传输...";
            stopManualCommandTransmission();
        }

        // 停止传输线程
        if (m_isTransmitting) {
            qDebug() << "停止数据传输线程...";
            m_transmissionThread->stopTransmission();
            m_isTransmitting = false;
        }

        // 停止数据采集线程（ECU→GS数据接收）
        qDebug() << "停止数据采集线程...";
        m_dataThread->stopCollection();

        // 停止绘图更新定时器
        qDebug() << "停止绘图更新定时器...";
        m_plotUpdateTimer->stop();

        // 停止数据记录
        qDebug() << "停止数据存储线程...";
        m_storageThread->stopRecording();



        qDebug() << "数据采集已停止 - 主线程ID:" << QThread::currentThreadId();
        addToHistory(QString("[%1] 数据采集已停止").arg(QDateTime::currentDateTime().toString("hh:mm:ss")));
    }

    qDebug() << "=== 数据采集状态切换完成 ===";
}



void MainWindow::onDataReceived(const SensorData &data)
{
    qDebug() << "UI线程接收数据 - 线程ID:" << QThread::currentThreadId();

    // 获取当前时间（相对于程序启动时间）
    static QDateTime startTime = QDateTime::currentDateTime();
    double currentTime = startTime.msecsTo(QDateTime::currentDateTime()) / 1000.0;

    // 使用互斥锁保护数据缓冲区的线程安全访问
    {
        QMutexLocker locker(&m_dataBufferMutex);

        // 添加数据到缓冲区 - 快速操作
        m_timeData.append(currentTime);
        m_rpmData.append(data.engineRPM);
        m_throttleData.append(data.throttlePos);
        m_cylinderTempData.append(data.cylinderTemp / 10.0);
        m_exhaustTempData.append(data.exhaustTemp / 10.0);
        m_rotorTempData.append(data.rotorTemp / 10.0);
        m_intakeTempData.append(data.intakeTemp / 10.0);
        m_fuelPressureData.append(data.fuelPressure / 10.0);
        m_intakePressureData.append(data.intakePressure / 10.0);

        // 限制数据缓冲区大小（保留最近1000个数据点）
        const int maxDataPoints = 1000;
        if (m_timeData.size() > maxDataPoints) {
            m_timeData.removeFirst();
            m_rpmData.removeFirst();
            m_throttleData.removeFirst();
            m_cylinderTempData.removeFirst();
            m_exhaustTempData.removeFirst();
            m_rotorTempData.removeFirst();
            m_intakeTempData.removeFirst();
            m_fuelPressureData.removeFirst();
            m_intakePressureData.removeFirst();
        }
    }

    // 将数据发送到存储线程进行异步保存
    if (m_isCollecting && m_storageThread) {
        m_storageThread->addDataToQueue(data);
    }

    // 更新通信状态指示灯
    updateCommStatusLED(true, true);

    // 检查传输停止条件 - 只在手动传输模式下检查
    if (m_commandTransmissionActive && !m_autoStopTransmission) {
        checkTransmissionStopCondition(data.currentCommand);
    }

    // 激活接收到的飞行指令LED并更新接收记录
    activateReceivedFlightLED(data.currentCommand);

    // 数据接收闪烁指示
    blinkRxDataLED();

    // 减少历史显示更新频率，避免UI卡顿
    static int updateCounter = 0;
    if (++updateCounter >= 20) { // 从10改为20，进一步减少更新频率
        updateCounter = 0;
        QString statusText = QString("转速:%1 RPM, 节气门:%2%, 缸温:%3°C")
                            .arg(data.engineRPM)
                            .arg(data.throttlePos)
                            .arg(data.cylinderTemp / 10.0, 0, 'f', 1);

        // 异步更新历史显示
        QTimer::singleShot(0, [this, statusText]() {
            addToHistory(QString("[%1] %2").arg(QDateTime::currentDateTime().toString("hh:mm:ss")).arg(statusText));
        });
    }
}

void MainWindow::onRawDataReceived(const QByteArray &data)
{
    // 增强的原始数据调试输出 - 包含详细的十六进制转储和分析
    QString hexData = data.toHex(' ').toUpper();

    // 详细的数据分析和调试输出
    static int totalBytesReceived = 0;
    static QElapsedTimer dataRateTimer;
    if (!dataRateTimer.isValid()) {
        dataRateTimer.start();
    }

    totalBytesReceived += data.size();

    // 每100个数据包输出一次详细调试信息
    static int rawUpdateCounter = 0;
    if (++rawUpdateCounter >= 100) {
        rawUpdateCounter = 0;

        // 计算数据接收速率
        double dataRate = (totalBytesReceived * 1000.0) / dataRateTimer.elapsed();

        qDebug() << "=== 原始数据调试报告 ===";
        qDebug() << "UI线程接收原始数据包 #" << (rawUpdateCounter + 1);
        qDebug() << "当前数据包大小:" << data.size() << "字节";
        qDebug() << "累计接收字节数:" << totalBytesReceived;
        qDebug() << "数据接收速率:" << QString::number(dataRate, 'f', 2) << "字节/秒";
        qDebug() << "主线程ID:" << QThread::currentThreadId();
        qDebug() << "十六进制数据:" << hexData;

        // 数据包结构分析（如果是完整的ECU帧）
        if (data.size() >= 17) {
            qDebug() << "数据包结构分析:";
            qDebug() << "  同步字节: 0x" << QString::number(static_cast<quint8>(data[0]), 16).toUpper()
                     << " 0x" << QString::number(static_cast<quint8>(data[1]), 16).toUpper();
            qDebug() << "  数据长度: " << data.size() << "字节";
            qDebug() << "  结束标记: 0x" << QString::number(static_cast<quint8>(data[data.size()-2]), 16).toUpper()
                     << " 0x" << QString::number(static_cast<quint8>(data[data.size()-1]), 16).toUpper();
        }
        qDebug() << "========================";

        // 异步更新历史显示
        int totalBytesReceivedCopy = totalBytesReceived; // 创建副本用于lambda捕获
        QTimer::singleShot(0, [this, hexData, dataRate, totalBytesReceivedCopy]() {
            addToHistory(QString("[%1] 原始数据: %2 (速率: %3 B/s, 累计: %4 B)")
                        .arg(QDateTime::currentDateTime().toString("hh:mm:ss"))
                        .arg(hexData.left(50) + (hexData.length() > 50 ? "..." : ""))
                        .arg(QString::number(dataRate, 'f', 1))
                        .arg(totalBytesReceivedCopy));
        });

        // 重置计数器
        totalBytesReceived = 0;
        dataRateTimer.restart();
    }
}

void MainWindow::updatePlots()
{
    // 使用互斥锁保护数据访问，创建数据副本避免长时间锁定 - 性能优化版本
    QVector<double> timeDataCopy, rpmDataCopy, throttleDataCopy;
    QVector<double> cylinderTempDataCopy, exhaustTempDataCopy, rotorTempDataCopy, intakeTempDataCopy;
    QVector<double> fuelPressureDataCopy, intakePressureDataCopy;

    {
        QMutexLocker locker(&m_dataBufferMutex);

        if (m_timeData.isEmpty()) return;

        // 减少不必要的重绘，只有数据变化时才更新
        static int lastDataSize = 0;
        if (m_timeData.size() == lastDataSize) return;
        lastDataSize = m_timeData.size();

        // 创建数据副本，快速释放锁
        timeDataCopy = m_timeData;
        rpmDataCopy = m_rpmData;
        throttleDataCopy = m_throttleData;
        cylinderTempDataCopy = m_cylinderTempData;
        exhaustTempDataCopy = m_exhaustTempData;
        rotorTempDataCopy = m_rotorTempData;
        intakeTempDataCopy = m_intakeTempData;
        fuelPressureDataCopy = m_fuelPressureData;
        intakePressureDataCopy = m_intakePressureData;
    }

    // 减少调试输出频率
    static int plotUpdateCount = 0;
    if (++plotUpdateCount % 50 == 0) {
        qDebug() << "更新图表（第" << plotUpdateCount << "次）- 数据点数:" << timeDataCopy.size()
                 << "线程ID:" << QThread::currentThreadId();
    }

    double timeRange = 30.0; // 显示最近30秒
    double currentTime = timeDataCopy.last();

    // 批量更新所有图表，减少重绘次数
    m_rpmPlot->graph(0)->setData(timeDataCopy, rpmDataCopy);
    m_rpmPlot->xAxis->setRange(currentTime - timeRange, currentTime);
    m_rpmPlot->yAxis->rescale();

    m_throttlePlot->graph(0)->setData(timeDataCopy, throttleDataCopy);
    m_throttlePlot->xAxis->setRange(currentTime - timeRange, currentTime);
    m_throttlePlot->yAxis->rescale();

    m_temperaturePlot->graph(0)->setData(timeDataCopy, cylinderTempDataCopy);
    m_temperaturePlot->graph(1)->setData(timeDataCopy, exhaustTempDataCopy);
    m_temperaturePlot->graph(2)->setData(timeDataCopy, rotorTempDataCopy);
    m_temperaturePlot->graph(3)->setData(timeDataCopy, intakeTempDataCopy);
    m_temperaturePlot->xAxis->setRange(currentTime - timeRange, currentTime);
    m_temperaturePlot->yAxis->rescale();

    m_pressurePlot->graph(0)->setData(timeDataCopy, fuelPressureDataCopy);
    m_pressurePlot->graph(1)->setData(timeDataCopy, intakePressureDataCopy);
    m_pressurePlot->xAxis->setRange(currentTime - timeRange, currentTime);
    m_pressurePlot->yAxis->rescale();

    // 统一重绘所有图表 - 使用队列重绘以避免阻塞
    m_rpmPlot->replot(QCustomPlot::rpQueuedReplot);
    m_throttlePlot->replot(QCustomPlot::rpQueuedReplot);
    m_temperaturePlot->replot(QCustomPlot::rpQueuedReplot);
    m_pressurePlot->replot(QCustomPlot::rpQueuedReplot);
}
// 发送飞行指令到ECU（使用线程安全的DataTransmissionThread）
void MainWindow::sendFlightCommand(FlightCommand cmd)
{
    if (!SerialPortManager::instance().isConnected()) {
        qDebug() << "地面控制站：错误，串口未连接，无法发送指令";
        addToHistory("错误: 串口未连接，无法发送指令");
        return;
    }

    if (!m_transmissionThread) {
        qDebug() << "地面控制站：错误，传输线程未初始化";
        addToHistory("错误: 传输线程未初始化");
        return;
    }

    // 使用线程安全的方式发送指令
    m_transmissionThread->sendCommand(cmd);

    qDebug() << "地面控制站：指令已提交到传输线程 - " << QString::number(static_cast<int>(cmd), 16);
}

// 存储线程相关槽函数实现
void MainWindow::onRecordingStarted(const QString &fileName)
{
    qDebug() << "数据记录已开始:" << fileName;
    addToHistory(QString("数据记录已开始: %1").arg(fileName));
}

void MainWindow::onRecordingStopped()
{
    qDebug() << "数据记录已停止";
    addToHistory("数据记录已停止");
}

void MainWindow::onRecordingError(const QString &error)
{
    qDebug() << "数据记录错误:" << error;
    addToHistory(QString("数据记录错误: %1").arg(error));
}

// 新增：通信状态变化槽函数
void MainWindow::onCommunicationStatusChanged(bool receiving)
{
    m_isReceivingData = receiving;

    if (receiving) {
        m_lastDataReceivedTimer.restart();
        updateCommStatusLED(true, true);
        qDebug() << "地面控制站：开始接收数据，通信状态更新为绿色 - 主线程ID:" << QThread::currentThreadId();
    } else {
        updateCommStatusLED(SerialPortManager::instance().isConnected(), false);
        qDebug() << "地面控制站：停止接收数据，通信状态更新 - 主线程ID:" << QThread::currentThreadId();
    }
}

// 清除所有图表数据的函数 - 增强版本，防止重新开始时的卡顿
void MainWindow::clearAllPlots()
{
    qDebug() << "开始清除所有图表数据并重置时间基准...";

    QMutexLocker locker(&m_dataBufferMutex);

    // 清除所有数据缓冲区
    m_timeData.clear();
    m_rpmData.clear();
    m_throttleData.clear();
    m_cylinderTempData.clear();
    m_exhaustTempData.clear();
    m_rotorTempData.clear();
    m_intakeTempData.clear();
    m_fuelPressureData.clear();
    m_intakePressureData.clear();

    // 重置时间基准 - 确保新的数据采集从0开始
    m_startTime = QDateTime::currentMSecsSinceEpoch();
    qDebug() << "时间基准已重置，新的起始时间戳:" << m_startTime;

    // 安全清除图表显示 - 添加空指针检查
    if (m_rpmPlot && m_rpmPlot->graph(0)) {
        m_rpmPlot->graph(0)->data()->clear();
    }
    if (m_throttlePlot && m_throttlePlot->graph(0)) {
        m_throttlePlot->graph(0)->data()->clear();
    }
    if (m_temperaturePlot) {
        for (int i = 0; i < m_temperaturePlot->graphCount(); ++i) {
            if (m_temperaturePlot->graph(i)) {
                m_temperaturePlot->graph(i)->data()->clear();
            }
        }
    }
    if (m_pressurePlot) {
        for (int i = 0; i < m_pressurePlot->graphCount(); ++i) {
            if (m_pressurePlot->graph(i)) {
                m_pressurePlot->graph(i)->data()->clear();
            }
        }
    }

    // 重置坐标轴范围，避免显示异常
    if (m_rpmPlot) {
        m_rpmPlot->xAxis->setRange(0, 60);
        m_rpmPlot->yAxis->setRange(0, 10000);
    }
    if (m_throttlePlot) {
        m_throttlePlot->xAxis->setRange(0, 60);
        m_throttlePlot->yAxis->setRange(0, 100);
    }
    if (m_temperaturePlot) {
        m_temperaturePlot->xAxis->setRange(0, 60);
        m_temperaturePlot->yAxis->setRange(0, 200);
    }
    if (m_pressurePlot) {
        m_pressurePlot->xAxis->setRange(0, 60);
        m_pressurePlot->yAxis->setRange(0, 150);
    }

    // 使用异步重绘避免UI卡顿
    QTimer::singleShot(0, [this]() {
        if (m_rpmPlot) m_rpmPlot->replot(QCustomPlot::rpQueuedReplot);
        if (m_throttlePlot) m_throttlePlot->replot(QCustomPlot::rpQueuedReplot);
        if (m_temperaturePlot) m_temperaturePlot->replot(QCustomPlot::rpQueuedReplot);
        if (m_pressurePlot) m_pressurePlot->replot(QCustomPlot::rpQueuedReplot);
        qDebug() << "所有图表异步重绘完成";
    });

    qDebug() << "所有图表数据已清除，时间基准已重置";
}

// 检查传输停止条件 - 当ECU返回的飞行指令状态与地面站当前指令匹配时停止传输
void MainWindow::checkTransmissionStopCondition(FlightCommand receivedCmd)
{
    // 只有在手动传输模式且有指令正在传输时才检查停止条件
    if (!m_commandTransmissionActive) {
        return;
    }

    // 检查ECU返回的飞行指令状态是否与地面站当前发送的指令匹配
    if (receivedCmd == m_currentFlightCommand) {
        // 状态匹配，自动停止手动传输
        m_autoStopTransmission = true;

        QString cmdName;
        switch (receivedCmd) {
            case CMD_START:  cmdName = "启动"; break;
            case CMD_STOP:   cmdName = "停机"; break;
            case CMD_IDLE:   cmdName = "怠速"; break;
            case CMD_FLIGHT: cmdName = "飞行"; break;
            default:         cmdName = "未知"; break;
        }

        qDebug() << "地面控制站：ECU状态匹配检测 - 接收到指令" << QString::number(static_cast<int>(receivedCmd), 16)
                 << "与当前发送指令" << QString::number(static_cast<int>(m_currentFlightCommand), 16) << "匹配，自动停止传输";

        addToHistory(QString("[%1] 状态匹配：ECU已确认%2指令，自动停止传输")
                    .arg(QDateTime::currentDateTime().toString("hh:mm:ss"))
                    .arg(cmdName));

        // 停止手动传输
        stopManualCommandTransmission();
    } else {
        // 状态不匹配，继续传输
        static int mismatchCount = 0;
        if (++mismatchCount % 20 == 0) { // 每20次不匹配输出一次调试信息
            qDebug() << "地面控制站：ECU状态不匹配 - 接收到指令" << QString::number(static_cast<int>(receivedCmd), 16)
                     << "，当前发送指令" << QString::number(static_cast<int>(m_currentFlightCommand), 16) << "，继续传输";
        }
    }
}

// 线程健康监控函数 - 性能优化版本
void MainWindow::monitorThreadHealth()
{
    static int monitorCount = 0;
    static QElapsedTimer lastWarningTime;

    // 减少监控频率，避免对主线程造成负担
    if (++monitorCount % 24 != 0) { // 从每次都检查改为每2分钟检查一次
        return;
    }

    QStringList threadStatus;
    QStringList warnings;

    // 快速检查数据采集线程状态
    if (m_dataThread) {
        bool isRunning = m_dataThread->isRunning();
        threadStatus << QString("数据采集线程: %1").arg(isRunning ? "运行中" : "已停止");

        if (m_isCollecting && !isRunning) {
            warnings << "数据采集线程异常停止";
        }
    }

    // 快速检查数据传输线程状态
    if (m_transmissionThread) {
        bool isRunning = m_transmissionThread->isRunning();
        threadStatus << QString("数据传输线程: %1").arg(isRunning ? "运行中" : "已停止");

        if (m_isCollecting && !isRunning) {
            warnings << "数据传输线程异常停止";
        }
    }

    // 快速检查数据存储线程状态
    if (m_storageThread) {
        bool isRunning = m_storageThread->isRunning();
        threadStatus << QString("数据存储线程: %1").arg(isRunning ? "运行中" : "已停止");

        if (m_isCollecting && !isRunning) {
            warnings << "数据存储线程异常停止";
        }
    }

    // 快速检查内存使用情况（减少锁定时间）
    int totalDataPoints = 0;
    {
        QMutexLocker locker(&m_dataBufferMutex);
        totalDataPoints = m_timeData.size();
    }

    if (totalDataPoints > 1500) { // 超过正常限制
        warnings << QString("数据缓冲区过大：%1个数据点").arg(totalDataPoints);
    }

    // 输出监控报告（减少输出频率）
    qDebug() << "线程健康监控报告:" << threadStatus.join(", ")
             << "主线程ID:" << QThread::currentThreadId();

    // 处理警告信息（避免频繁警告）
    if (!warnings.isEmpty()) {
        if (!lastWarningTime.isValid() || lastWarningTime.elapsed() > 30000) { // 30秒内不重复警告
            for (const QString &warning : warnings) {
                qDebug() << "警告：" << warning;
                // 异步添加到历史记录，避免阻塞
                QTimer::singleShot(0, [this, warning]() {
                    addToHistory(QString("警告: %1").arg(warning));
                });
            }
            lastWarningTime.restart();
        }
    }
}

void MainWindow::addToHistory(const QString &message)
{
    // 性能优化版本：减少UI阻塞操作

    // 添加消息到历史显示
    m_dataHistory->append(message);

    // 优化的历史记录管理：减少频繁的文档操作
    static int messageCount = 0;
    if (++messageCount % 50 == 0) { // 每50条消息检查一次
        QTextDocument *doc = m_dataHistory->document();
        if (doc->blockCount() > 1000) {
            // 使用更高效的方式清理历史记录
            QTextCursor cursor = m_dataHistory->textCursor();
            cursor.movePosition(QTextCursor::Start);
            cursor.movePosition(QTextCursor::Down, QTextCursor::KeepAnchor, 200); // 一次删除更多行
            cursor.removeSelectedText();

            qDebug() << "历史记录清理：删除了200行旧记录，当前行数:" << doc->blockCount();
        }
    }

    // 减少自动滚动频率，避免频繁UI更新
    static int scrollCount = 0;
    if (++scrollCount % 10 == 0) { // 每10条消息滚动一次
        m_dataHistory->moveCursor(QTextCursor::End);
    }
}

void MainWindow::setLEDStatus(QLabel *led, bool active)
{
    QString ledStyleInactive =
        "QLabel {"
        "    background-color: #404040;"
        "    border: 2px solid #606060;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "}";

    QString ledStyleActive =
        "QLabel {"
        "    background-color: #00FF00;"
        "    border: 2px solid #00AA00;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "    box-shadow: 0 0 10px #00FF00;"
        "}";

    led->setStyleSheet(active ? ledStyleActive : ledStyleInactive);
}

// 激活飞行状态指示灯（重新设计：实现状态保持逻辑）
void MainWindow::activateFlightLED(FlightCommand cmd)
{
    // 首先关闭所有飞行状态指示灯
    setLEDStatus(m_takeoffLED, false);
    setLEDStatus(m_landLED, false);
    setLEDStatus(m_hoverLED, false);
    setLEDStatus(m_returnLED, false);

    // 停止所有飞行状态LED定时器（移除延迟恢复机制）
    m_takeoffLEDTimer->stop();
    m_landLEDTimer->stop();
    m_hoverLEDTimer->stop();
    m_returnLEDTimer->stop();

    // 更新当前飞行状态
    m_currentFlightCommand = cmd;

    // 根据新指令激活对应的状态指示灯（持续点亮）
    switch (cmd) {
        case CMD_START:         // 0x04 - 启动
            setLEDStatus(m_takeoffLED, true);
            qDebug() << "地面控制站：启动指示灯激活并保持常亮状态";
            break;
        case CMD_STOP:          // 0x00 - 停机
            setLEDStatus(m_landLED, true);
            qDebug() << "地面控制站：停机指示灯激活并保持常亮状态";
            break;
        case CMD_IDLE:          // 0x05 - 怠速
            setLEDStatus(m_hoverLED, true);
            qDebug() << "地面控制站：怠速指示灯激活并保持常亮状态";
            break;
        case CMD_FLIGHT:        // 0x08 - 飞行油门控制
            setLEDStatus(m_returnLED, true);
            qDebug() << "地面控制站：飞行指示灯激活并保持常亮状态";
            break;
        default:
            qDebug() << "地面控制站：未知飞行指令，所有状态指示灯关闭";
            break;
    }

    qDebug() << "地面控制站：飞行状态切换完成，当前状态:" << QString::number(static_cast<int>(cmd), 16).toUpper();
}

// 激活接收到的飞行指令LED（新增）
void MainWindow::activateReceivedFlightLED(FlightCommand cmd)
{
    // 首先关闭所有接收飞行状态指示灯
    setLEDStatus(m_rxTakeoffLED, false);
    setLEDStatus(m_rxLandLED, false);
    setLEDStatus(m_rxHoverLED, false);
    setLEDStatus(m_rxReturnLED, false);

    // 停止所有接收飞行状态LED定时器
    m_rxTakeoffLEDTimer->stop();
    m_rxLandLEDTimer->stop();
    m_rxHoverLEDTimer->stop();
    m_rxReturnLEDTimer->stop();

    // 根据接收到的指令激活对应的状态指示灯（持续点亮）
    QString cmdName;
    switch (cmd) {
        case CMD_START:         // 0x04 - 启动
            setLEDStatus(m_rxTakeoffLED, true);
            cmdName = "启动";
            qDebug() << "地面控制站：接收启动指示灯激活并保持常亮状态";
            break;
        case CMD_STOP:          // 0x00 - 停机
            setLEDStatus(m_rxLandLED, true);
            cmdName = "停机";
            qDebug() << "地面控制站：接收停机指示灯激活并保持常亮状态";
            break;
        case CMD_IDLE:          // 0x05 - 怠速
            setLEDStatus(m_rxHoverLED, true);
            cmdName = "怠速";
            qDebug() << "地面控制站：接收怠速指示灯激活并保持常亮状态";
            break;
        case CMD_FLIGHT:        // 0x08 - 飞行油门控制
            setLEDStatus(m_rxReturnLED, true);
            cmdName = "飞行";
            qDebug() << "地面控制站：接收飞行指示灯激活并保持常亮状态";
            break;
        default:
            cmdName = "未知";
            qDebug() << "地面控制站：接收到未知飞行指令，所有接收状态指示灯关闭";
            break;
    }

    // 更新接收记录标签
    m_lastReceivedLabel->setText(QString("最后接收: %1 (%2)")
                                .arg(cmdName)
                                .arg(QDateTime::currentDateTime().toString("hh:mm:ss")));

    qDebug() << "地面控制站：接收飞行状态切换完成，接收状态:" << QString::number(static_cast<int>(cmd), 16).toUpper();
}

void MainWindow::updateCommStatusLED(bool connected, bool receiving)
{
    QString commLEDStyleRed =
        "QLabel {"
        "    background-color: #FF0000;"
        "    border: 2px solid #AA0000;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "}";

    QString commLEDStyleGreen =
        "QLabel {"
        "    background-color: #00FF00;"
        "    border: 2px solid #00AA00;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "    box-shadow: 0 0 10px #00FF00;"
        "}";

    QString commLEDStyleYellow =
        "QLabel {"
        "    background-color: #FFFF00;"
        "    border: 2px solid #AAAA00;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "}";

    if (connected && receiving) {
        m_commStatusLED->setStyleSheet(commLEDStyleGreen);
    } else if (connected) {
        m_commStatusLED->setStyleSheet(commLEDStyleYellow);
    } else {
        m_commStatusLED->setStyleSheet(commLEDStyleRed);
    }
}

// 数据接收闪烁指示（新增）- 事件驱动的单次闪烁
void MainWindow::blinkRxDataLED()
{
    // 每次数据接收事件闪烁一次：点亮150ms后熄灭
    setLEDStatus(m_rxDataLED, true);
    m_rxDataBlinkTimer->start(150); // 缩短闪烁时间，提高响应性

    // 更新最后接收时间
    m_lastDataReceivedTimer.restart();
}

// 传输闪烁指示（新增）- 事件驱动的单次闪烁
void MainWindow::blinkTransmissionLED()
{
    // 每次数据发送事件闪烁一次：点亮150ms后熄灭
    // 临时改变通信LED颜色表示发送事件
    QString transmissionLEDStyle =
        "QLabel {"
        "    background-color: #00FFFF;" // 青色表示发送
        "    border: 2px solid #00AAAA;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "    box-shadow: 0 0 10px #00FFFF;"
        "}";

    m_commStatusLED->setStyleSheet(transmissionLEDStyle);
    m_transmissionBlinkTimer->start(150); // 缩短闪烁时间，提高响应性
}

// 更新传输记录（新增）
void MainWindow::updateTransmissionRecord(FlightCommand cmd)
{
    QString cmdName;
    switch (cmd) {
        case CMD_START:  cmdName = "启动"; break;
        case CMD_STOP:   cmdName = "停机"; break;
        case CMD_IDLE:   cmdName = "怠速"; break;
        case CMD_FLIGHT: cmdName = "飞行"; break;
        default:         cmdName = "未知"; break;
    }

    m_lastTransmissionLabel->setText(QString("最后发送: %1 (%2)")
                                    .arg(cmdName)
                                    .arg(QDateTime::currentDateTime().toString("hh:mm:ss")));
}

// 开始手动指令传输（新增）
void MainWindow::startManualCommandTransmission(FlightCommand cmd)
{
    qDebug() << "地面控制站：开始手动指令传输 - " << QString::number(static_cast<int>(cmd), 16);

    // 检查串口连接
    if (!SerialPortManager::instance().isConnected()) {
        qDebug() << "地面控制站：错误，串口未连接，无法发送指令";
        addToHistory("错误: 串口未连接，无法发送指令");
        return;
    }

    // 停止之前的传输（如果有）
    if (m_commandTransmissionActive) {
        stopManualCommandTransmission();
    }

    // 设置新的传输参数
    m_pendingCommand = cmd;
    m_currentFlightCommand = cmd;
    m_commandTransmissionActive = true;
    m_autoStopTransmission = false;

    // 启动传输线程（如果尚未启动）
    if (!m_isTransmitting) {
        qDebug() << "地面控制站：启动传输线程...";
        m_transmissionThread->startTransmission();
        m_isTransmitting = true;
    }

    // 开始手动传输特定指令
    m_transmissionThread->startManualTransmission(cmd);

    qDebug() << "地面控制站：手动指令传输已启动，指令:" << QString::number(static_cast<int>(cmd), 16);
}

// 停止手动指令传输（新增）
void MainWindow::stopManualCommandTransmission()
{
    qDebug() << "地面控制站：停止手动指令传输";

    m_commandTransmissionActive = false;

    if (m_transmissionThread) {
        m_transmissionThread->stopManualTransmission();
    }

    QString cmdName;
    switch (m_pendingCommand) {
        case CMD_START:  cmdName = "启动"; break;
        case CMD_STOP:   cmdName = "停机"; break;
        case CMD_IDLE:   cmdName = "怠速"; break;
        case CMD_FLIGHT: cmdName = "飞行"; break;
        default:         cmdName = "未知"; break;
    }

    m_flightStatus->setText(QString("状态: %1指令传输完成").arg(cmdName));
    addToHistory(QString("[%1] %2指令传输完成").arg(QDateTime::currentDateTime().toString("hh:mm:ss")).arg(cmdName));

    qDebug() << "地面控制站：手动指令传输已停止";
}

// LED定时器槽函数（已废弃：改为状态保持逻辑，不再自动恢复）
void MainWindow::onTakeoffLEDTimeout()
{
    // 不再自动关闭指示灯，状态由新指令切换时控制
    qDebug() << "地面控制站：启动指示灯定时器触发（已废弃，状态保持模式）";
}

void MainWindow::onLandLEDTimeout()
{
    // 不再自动关闭指示灯，状态由新指令切换时控制
    qDebug() << "地面控制站：停机指示灯定时器触发（已废弃，状态保持模式）";
}

void MainWindow::onHoverLEDTimeout()
{
    // 不再自动关闭指示灯，状态由新指令切换时控制
    qDebug() << "地面控制站：怠速指示灯定时器触发（已废弃，状态保持模式）";
}

void MainWindow::onReturnLEDTimeout()
{
    // 不再自动关闭指示灯，状态由新指令切换时控制
    qDebug() << "地面控制站：飞行指示灯定时器触发（已废弃，状态保持模式）";
}

// 新增接收LED定时器槽函数
void MainWindow::onRxTakeoffLEDTimeout()
{
    qDebug() << "地面控制站：接收启动指示灯定时器触发（状态保持模式）";
}

void MainWindow::onRxLandLEDTimeout()
{
    qDebug() << "地面控制站：接收停机指示灯定时器触发（状态保持模式）";
}

void MainWindow::onRxHoverLEDTimeout()
{
    qDebug() << "地面控制站：接收怠速指示灯定时器触发（状态保持模式）";
}

void MainWindow::onRxReturnLEDTimeout()
{
    qDebug() << "地面控制站：接收飞行指示灯定时器触发（状态保持模式）";
}

void MainWindow::onRxDataBlink()
{
    // 数据接收闪烁结束，熄灭LED
    setLEDStatus(m_rxDataLED, false);
    qDebug() << "地面控制站：数据接收闪烁结束";
}

void MainWindow::onTransmissionBlink()
{
    // 传输闪烁结束，恢复通信状态LED
    updateCommStatusLED(SerialPortManager::instance().isConnected(), m_isReceivingData);
    qDebug() << "地面控制站：传输闪烁结束，恢复通信状态";
}

// DataTransmissionThread 实现 - 专门处理GS→ECU指令发送
DataTransmissionThread::DataTransmissionThread(QObject *parent)
    : QThread(parent), m_running(0), m_manualTransmissionActive(0),
      m_manualCommand(CMD_STOP), m_totalCommandsSent(0)
{
    qDebug() << "数据传输线程对象创建 - 主线程ID:" << QThread::currentThreadId();
    m_performanceTimer.start();
}

DataTransmissionThread::~DataTransmissionThread()
{
    qDebug() << "数据传输线程析构开始...";
    stopTransmission();
    qDebug() << "数据传输线程对象销毁完成";
}



void DataTransmissionThread::startTransmission()
{
    if (m_running.loadAcquire() == 0) {
        m_running.storeRelease(1);
        if (!isRunning()) {
            start();
            qDebug() << "数据传输线程：启动线程 - 使用原子操作确保线程安全 - 线程ID:" << QThread::currentThreadId();
        } else {
            qDebug() << "数据传输线程：线程已在运行";
        }
    }
}

void DataTransmissionThread::stopTransmission()
{
    qDebug() << "数据传输线程：开始停止流程 - 使用原子操作设置停止标志";

    m_running.storeRelease(0); // 原子操作设置停止标志

    // 唤醒等待中的线程
    {
        QMutexLocker locker(&m_commandMutex);
        m_commandAvailable.wakeAll();
    }

    if (isRunning()) {
        if (!wait(3000)) {
            qDebug() << "警告：数据传输线程未能在3秒内正常结束，强制终止";
            terminate();
            wait(1000);
        } else {
            qDebug() << "数据传输线程：正常结束";
        }
    }
}

// 线程安全的指令发送接口 - 性能优化版本
void DataTransmissionThread::sendCommand(FlightCommand cmd)
{
    QMutexLocker locker(&m_commandMutex);
    m_commandQueue.enqueue(cmd);
    m_commandAvailable.wakeOne(); // 唤醒发送线程

    // 减少调试输出频率
    static int commandCount = 0;
    if (++commandCount % 10 == 0 || cmd != CMD_STOP) { // 非停机指令总是输出
        qDebug() << "数据传输线程：指令已加入队列 - " << QString::number(static_cast<int>(cmd), 16)
                 << "（队列中第" << commandCount << "个指令）";
    }
}

// 开始手动传输特定指令（新增）
void DataTransmissionThread::startManualTransmission(FlightCommand cmd)
{
    QMutexLocker locker(&m_manualCommandMutex);
    m_manualCommand = cmd;
    m_manualTransmissionActive.storeRelease(1);
    qDebug() << "数据传输线程：开始手动传输指令 - " << QString::number(static_cast<int>(cmd), 16);
}

// 停止手动传输（新增）
void DataTransmissionThread::stopManualTransmission()
{
    m_manualTransmissionActive.storeRelease(0);
    qDebug() << "数据传输线程：停止手动传输";
}

void DataTransmissionThread::run()
{
    qDebug() << "数据传输线程启动 - 线程ID:" << QThread::currentThreadId();

    // 定时发送计时器（每1000ms发送一次）
    QElapsedTimer sendTimer;
    sendTimer.start();
    const qint64 sendInterval = 1000; // 1000ms间隔

    while (m_running.loadAcquire() != 0) {
        // 检查是否有手动传输激活
        bool manualActive = m_manualTransmissionActive.loadAcquire() != 0;
        FlightCommand currentCommand = CMD_STOP;

        if (manualActive) {
            // 手动传输模式：获取手动指令
            QMutexLocker locker(&m_manualCommandMutex);
            currentCommand = m_manualCommand;
        } else {
            // 非手动传输模式：检查队列中的指令（保持兼容性）
            QMutexLocker locker(&m_commandMutex);
            if (!m_commandQueue.isEmpty()) {
                currentCommand = m_commandQueue.dequeue();
            }
        }

        // 只有在手动传输模式下或队列有指令时才发送
        bool shouldSend = manualActive || !m_commandQueue.isEmpty();

        // 检查是否到了发送时间且需要发送
        if (shouldSend && sendTimer.elapsed() >= sendInterval) {
            // 使用串口管理器检查连接状态并发送数据
            if (SerialPortManager::instance().isConnected()) {
                // 构建并发送GS→ECU指令帧
                GSToECUFrame frame = buildGSFrame(currentCommand);

                QByteArray data(reinterpret_cast<const char*>(&frame), sizeof(GSToECUFrame));
                qint64 bytesWritten = SerialPortManager::instance().writeData(data);

                if (bytesWritten == data.size()) {
                    emit commandSent(currentCommand);
                    m_totalCommandsSent.fetchAndAddRelaxed(1);

                    // 减少成功发送的调试输出频率
                    static int sendCount = 0;
                    if (++sendCount % 50 == 0) { // 每50次发送输出一次
                        qDebug() << "数据传输线程：成功发送指令帧（已发送" << sendCount << "次）- 当前指令:"
                                 << QString::number(static_cast<int>(currentCommand), 16)
                                 << "模式:" << (manualActive ? "手动" : "队列")
                                 << " - 线程ID:" << QThread::currentThreadId();
                    }
                } else {
                    emit transmissionError(QString("指令发送失败，期望%1字节，实际%2字节").arg(data.size()).arg(bytesWritten));
                }
            }

            sendTimer.restart(); // 重置计时器

            // 增强的性能统计和线程健康监控
            if (m_performanceTimer.elapsed() >= 10000) {
                int totalCommands = m_totalCommandsSent.loadAcquire();
                double commandRate = (totalCommands * 1000.0) / m_performanceTimer.elapsed();

                qDebug() << "=== 数据传输线程性能报告 ===";
                qDebug() << "线程ID:" << QThread::currentThreadId();
                qDebug() << "运行时间:" << m_performanceTimer.elapsed() << "毫秒";
                qDebug() << "发送指令数:" << totalCommands << "条";
                qDebug() << "指令发送速率:" << QString::number(commandRate, 'f', 2) << "指令/秒";
                qDebug() << "当前指令:" << QString::number(static_cast<int>(currentCommand), 16).toUpper();
                qDebug() << "手动传输模式:" << (manualActive ? "激活" : "未激活");
                qDebug() << "指令队列大小:" << m_commandQueue.size() << "条";
                qDebug() << "串口连接状态:" << (SerialPortManager::instance().isConnected() ? "已连接" : "未连接");
                qDebug() << "发送间隔:" << sendInterval << "毫秒";
                qDebug() << "距离下次发送:" << (sendInterval - sendTimer.elapsed()) << "毫秒";
                qDebug() << "========================";

                m_performanceTimer.restart();
                m_totalCommandsSent.storeRelease(0);
            }
        }

        // 优化的等待机制：动态调整等待时间
        {
            QMutexLocker locker(&m_commandMutex);
            if (!shouldSend && m_running.loadAcquire() != 0) {
                // 如果没有需要发送的内容，等待更长时间
                m_commandAvailable.wait(&m_commandMutex, 100);
            } else if (m_running.loadAcquire() != 0) {
                // 根据发送间隔动态调整等待时间，避免不必要的唤醒
                qint64 timeUntilNextSend = sendInterval - sendTimer.elapsed();
                int waitTime = qMin(static_cast<int>(qMax(timeUntilNextSend, 10LL)), 100);
                m_commandAvailable.wait(&m_commandMutex, waitTime);
            }
        }
    }

    qDebug() << "数据传输线程结束 - 线程ID:" << QThread::currentThreadId();
}

// 计算校验和 - 使用数据之和的低8位（符合实际协议规范）
quint8 DataTransmissionThread::calculateChecksum(const quint8 *data, int length)
{
    quint16 sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    return static_cast<quint8>(sum & 0xFF);
}

// 构建GS→ECU指令帧（6字节）- 性能优化版本
GSToECUFrame DataTransmissionThread::buildGSFrame(FlightCommand cmd)
{
    GSToECUFrame frame;

    // 设置同步字节
    frame.sync1 = 0x9F;
    frame.sync2 = 0x9F;

    // 设置飞行指令
    frame.flightCommand = static_cast<quint8>(cmd);

    // 设置结束标记
    frame.endMarker1 = 0x0D;
    frame.endMarker2 = 0x0A;

    // 计算校验和（0~2字节的和）
    frame.checksum = calculateChecksum(reinterpret_cast<const quint8*>(&frame), 3);

    // 减少调试输出频率
    static int frameCount = 0;
    static FlightCommand lastCmd = static_cast<FlightCommand>(0xFF); // 初始化为无效值
    if (++frameCount % 100 == 0 || cmd != lastCmd) {
        qDebug() << "数据传输线程：构建GS指令帧完成（已构建" << frameCount << "帧）- 指令:"
                 << QString::number(static_cast<int>(cmd), 16) << "，校验和:" << QString::number(frame.checksum, 16);
        lastCmd = cmd;
    }

    return frame;
}

// 包含MOC生成的代码
#include "mainwindow.moc"
