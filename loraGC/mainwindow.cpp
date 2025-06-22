#include "mainwindow.h"
#include "./ui_mainwindow.h"

// DataStorageThread 实现 - 专用数据存储线程
DataStorageThread::DataStorageThread(QObject *parent)
    : QThread(parent), m_running(false), m_recording(false),
      m_csvStream(nullptr), m_csvFile(nullptr)
{
    qDebug() << "数据存储线程对象创建 - 线程ID:" << QThread::currentThreadId();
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
            qDebug() << "数据存储线程：队列已满，移除旧数据";
        }
    }
}

void DataStorageThread::run()
{
    qDebug() << "数据存储线程启动 - 线程ID:" << QThread::currentThreadId();

    while (m_running) {
        QMutexLocker locker(&m_mutex);

        // 等待数据或状态变化
        if (m_dataQueue.isEmpty() && m_running) {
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

    // 如果处理了数据，刷新文件缓冲区
    if (processedCount > 0 && m_csvStream) {
        m_csvStream->flush();
        qint64 elapsed = timer.elapsed();
        qDebug() << "数据存储线程：批量处理了" << processedCount << "条数据，耗时" << elapsed << "ms，队列剩余" << m_dataQueue.size() << "条";

        // 性能警告
        if (elapsed > 100) {
            qDebug() << "警告：数据存储处理耗时过长，可能影响性能";
        }
    }
}

void DataStorageThread::writeDataToCSV(const SensorData &data)
{
    if (!m_csvStream) return;

    QString currentTime = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss.zzz");

    *m_csvStream << data.timestamp << ","
                 << currentTime << ","
                 << data.engineRPM << ","
                 << data.throttlePos << ","
                 << (data.cylinderTemp / 10.0) << ","
                 << (data.exhaustTemp / 10.0) << ","
                 << (data.rotorTemp / 10.0) << ","
                 << (data.intakeTemp / 10.0) << ","
                 << (data.fuelPressure / 10.0) << ","
                 << (data.intakePressure / 10.0) << "\n";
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

        // 写入CSV头部
        *m_csvStream << "时间戳,系统时间,转速(RPM),节气门位置(%),缸温(°C),排温(°C),转子温度(°C),进气温度(°C),燃油压力(kPa),进气压力(kPa)\n";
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

// DataCollectionThread 实现 - 线程安全优化版本
DataCollectionThread::DataCollectionThread(QObject *parent)
    : QThread(parent), m_serialPort(nullptr), m_running(0)
{
    qDebug() << "数据采集线程对象创建 - 主线程ID:" << QThread::currentThreadId();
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

void DataCollectionThread::setSerialPort(QSerialPort *port)
{
    QMutexLocker locker(&m_serialMutex);
    m_serialPort = port;
    qDebug() << "数据采集线程：设置串口对象" << (port ? "成功" : "为空") << " - 使用线程安全互斥锁";
}

void DataCollectionThread::startCollection()
{
    if (m_running.loadAcquire() == 0 && m_serialPort) {
        m_running.storeRelease(1);
        if (!isRunning()) {
            start();
            qDebug() << "数据采集线程：启动线程 - 使用原子操作确保线程安全";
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

        // 检查串口状态（使用互斥锁保护串口访问）
        QSerialPort *currentPort = nullptr;
        {
            QMutexLocker locker(&m_serialMutex);
            currentPort = m_serialPort;
        }

        if (!currentPort || !currentPort->isOpen()) {
            msleep(100); // 串口未连接时减少CPU占用
            continue;
        }

        try {
            // 使用非阻塞方式检查数据可用性
            if (currentPort->bytesAvailable() > 0 || currentPort->waitForReadyRead(50)) {
                QByteArray newData = currentPort->readAll();
                if (!newData.isEmpty()) {
                    dataBuffer.append(newData);
                    totalBytesReceived += newData.size();
                    qDebug() << "线程接收数据，新数据:" << newData.size() << "字节，缓冲区总计:" << dataBuffer.size() << "字节，累计接收:" << totalBytesReceived << "字节";

                    // 发送原始数据信号
                    emit rawDataReceived(newData);

                    // 解析数据帧 - 处理缓冲区中的完整帧
                    int framesProcessed = processDataBuffer(dataBuffer);
                    totalFramesProcessed += framesProcessed;

                    // 重置错误计数
                    consecutiveErrors = 0;

                    // 每处理100帧输出一次性能统计
                    if (totalFramesProcessed > 0 && totalFramesProcessed % 100 == 0) {
                        qint64 elapsed = performanceTimer.elapsed();
                        double frameRate = (totalFramesProcessed * 1000.0) / elapsed;
                        double dataRate = (totalBytesReceived * 1000.0) / elapsed;
                        qDebug() << "数据采集性能统计：已处理" << totalFramesProcessed << "帧，帧率" << QString::number(frameRate, 'f', 2) << "fps，数据率" << QString::number(dataRate, 'f', 2) << "bytes/s";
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

        // 减少CPU占用，但保持响应性
        msleep(20);
    }

    qDebug() << "数据采集线程结束 - 线程ID:" << QThread::currentThreadId();
}

// 处理数据缓冲区，查找并解析ECU→GS数据帧（17字节）
int DataCollectionThread::processDataBuffer(QByteArray &buffer)
{
    int framesProcessed = 0;
    const int frameSize = sizeof(ECUToGSFrame); // 17字节

    qDebug() << "数据采集线程：处理数据缓冲区，当前缓冲区大小" << buffer.size() << "字节";

    while (buffer.size() >= frameSize) {
        // 查找ECU→GS帧的同步字节（0x7F 0x7F）
        int syncIndex = -1;
        for (int i = 0; i <= buffer.size() - 2; i++) {
            if (static_cast<quint8>(buffer[i]) == 0x7F && static_cast<quint8>(buffer[i + 1]) == 0x7F) {
                syncIndex = i;
                qDebug() << "数据采集线程：找到ECU同步字节，位置" << syncIndex;
                break;
            }
        }

        if (syncIndex == -1) {
            // 没有找到同步字节，清空缓冲区
            qDebug() << "数据采集线程：未找到ECU同步字节，清空缓冲区";
            buffer.clear();
            break;
        }

        // 移除同步字节之前的无效数据
        if (syncIndex > 0) {
            buffer = buffer.mid(syncIndex);
            qDebug() << "数据采集线程：移除" << syncIndex << "字节无效数据，剩余" << buffer.size() << "字节";
        }

        // 检查是否有完整的ECU数据帧
        if (buffer.size() < frameSize) {
            qDebug() << "数据采集线程：数据不足，需要" << frameSize << "字节，当前" << buffer.size() << "字节";
            break;
        }

        // 提取ECU数据帧
        ECUToGSFrame ecuFrame;
        memcpy(&ecuFrame, buffer.constData(), frameSize);

        // 验证ECU数据帧
        if (validateECUFrame(ecuFrame)) {
            qDebug() << "数据采集线程：ECU数据帧验证成功，开始解析";

            // 解析ECU数据帧为传感器数据
            SensorData sensorData = parseECUFrame(ecuFrame);

            // 发送解析后的传感器数据
            emit dataReceived(sensorData);
            framesProcessed++;

            // 移除已处理的完整帧
            buffer = buffer.mid(frameSize);
            qDebug() << "数据采集线程：成功处理ECU数据帧，剩余缓冲区" << buffer.size() << "字节";
        } else {
            // 帧验证失败，移除第一个字节继续查找
            buffer = buffer.mid(1);
            qDebug() << "数据采集线程：ECU数据帧验证失败，移除1字节继续查找";
        }
    }

    qDebug() << "数据采集线程：本次处理完成，共处理" << framesProcessed << "个有效帧";
    return framesProcessed;
}

// 计算校验和 - 使用数据之和的低8位（符合实际协议规范）
quint8 DataCollectionThread::calculateChecksum(const quint8 *data, int length)
{
    quint16 sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    qDebug() << "数据采集线程：计算校验和，数据长度" << length << "，和值" << sum << "，低8位" << (sum & 0xFF);
    return static_cast<quint8>(sum & 0xFF); // 返回低8位
}

// 验证ECU→GS数据帧（17字节）
bool DataCollectionThread::validateECUFrame(const ECUToGSFrame &frame)
{
    // 验证同步字节
    if (frame.sync1 != 0x7F || frame.sync2 != 0x7F) {
        qDebug() << "数据采集线程：同步字节验证失败，期望0x7F 0x7F，实际"
                 << QString::number(frame.sync1, 16) << QString::number(frame.sync2, 16);
        return false;
    }

    // 验证结束标记
    if (frame.endMarker1 != 0x0D || frame.endMarker2 != 0x0A) {
        qDebug() << "数据采集线程：结束标记验证失败，期望0x0D 0x0A，实际"
                 << QString::number(frame.endMarker1, 16) << QString::number(frame.endMarker2, 16);
        return false;
    }

    // 计算并验证校验和（0~12字节的和）
    quint8 calculatedChecksum = calculateChecksum(
        reinterpret_cast<const quint8*>(&frame), 13
    );

    if (calculatedChecksum != frame.checksum) {
        qDebug() << "数据采集线程：校验和验证失败，期望" << QString::number(frame.checksum, 16)
                 << "，计算得到" << QString::number(calculatedChecksum, 16);
        return false;
    }

    qDebug() << "数据采集线程：ECU数据帧验证成功 - 线程ID:" << QThread::currentThreadId();
    return true;
}

// 解析ECU数据帧为传感器数据结构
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

    qDebug() << "数据采集线程：解析ECU数据帧完成 - 转速:" << data.engineRPM
             << "RPM，节气门:" << data.throttlePos << "%，缸温:" << data.cylinderTemp
             << "°C，排温:" << data.exhaustTemp << "°C";

    return data;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_serialPort(nullptr)
    , m_isCollecting(false)
    , m_dataThread(nullptr)
    , m_storageThread(nullptr)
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

    // 创建数据传输线程（GS→ECU指令发送）
    m_transmissionThread = new DataTransmissionThread(this);
    // 使用队列连接确保线程安全
    connect(m_transmissionThread, &DataTransmissionThread::commandSent,
            this, [this](FlightCommand cmd) {
                qDebug() << "地面控制站：指令发送确认 - " << QString::number(static_cast<int>(cmd), 16);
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

    // 顶部控制区域 - 修复布局
    QWidget *topControlWidget = new QWidget(this);
    topControlWidget->setMinimumHeight(180); // 设置最小高度确保内容显示
    topControlWidget->setMaximumHeight(220); // 增加最大高度避免重叠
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

    // 飞行状态指示灯区域
    QGroupBox *statusLEDGroup = new QGroupBox("飞行状态指示", this);
    statusLEDGroup->setMinimumHeight(60); // 设置最小高度
    statusLEDGroup->setMaximumHeight(80); // 增加最大高度
    QHBoxLayout *statusLEDLayout = new QHBoxLayout(statusLEDGroup);
    statusLEDLayout->setSpacing(15); // 增加间距
    statusLEDLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    // 创建状态指示灯
    m_takeoffLED = new QLabel(this);
    m_landLED = new QLabel(this);
    m_hoverLED = new QLabel(this);
    m_returnLED = new QLabel(this);
    m_commStatusLED = new QLabel(this);

    // 添加指示灯和标签（匹配新的飞行指令）
    statusLEDLayout->addWidget(new QLabel("启动:", this));
    statusLEDLayout->addWidget(m_takeoffLED);
    statusLEDLayout->addWidget(new QLabel("停机:", this));
    statusLEDLayout->addWidget(m_landLED);
    statusLEDLayout->addWidget(new QLabel("怠速:", this));
    statusLEDLayout->addWidget(m_hoverLED);
    statusLEDLayout->addWidget(new QLabel("飞行:", this));
    statusLEDLayout->addWidget(m_returnLED);
    statusLEDLayout->addWidget(new QLabel("通信:", this));
    statusLEDLayout->addWidget(m_commStatusLED);
    statusLEDLayout->addStretch();

    topControlLayout->addWidget(statusLEDGroup);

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

    // 设置初始样式
    m_takeoffLED->setStyleSheet(ledStyleInactive);
    m_landLED->setStyleSheet(ledStyleInactive);
    m_hoverLED->setStyleSheet(ledStyleInactive);
    m_returnLED->setStyleSheet(ledStyleInactive);
    m_commStatusLED->setStyleSheet(commLEDStyleRed);

    // 创建定时器
    m_takeoffLEDTimer = new QTimer(this);
    m_landLEDTimer = new QTimer(this);
    m_hoverLEDTimer = new QTimer(this);
    m_returnLEDTimer = new QTimer(this);

    m_takeoffLEDTimer->setSingleShot(true);
    m_landLEDTimer->setSingleShot(true);
    m_hoverLEDTimer->setSingleShot(true);
    m_returnLEDTimer->setSingleShot(true);

    // 连接定时器信号
    connect(m_takeoffLEDTimer, &QTimer::timeout, this, &MainWindow::onTakeoffLEDTimeout);
    connect(m_landLEDTimer, &QTimer::timeout, this, &MainWindow::onLandLEDTimeout);
    connect(m_hoverLEDTimer, &QTimer::timeout, this, &MainWindow::onHoverLEDTimeout);
    connect(m_returnLEDTimer, &QTimer::timeout, this, &MainWindow::onReturnLEDTimeout);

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
    if (!m_serialPort->isOpen()) {
        // 连接串口
        QString portName = m_portComboBox->currentData().toString();
        if (portName.isEmpty()) {
            qDebug() << "错误: 未选择有效串口";
            return;
        }

        m_serialPort->setPortName(portName);

        if (m_serialPort->open(QIODevice::ReadWrite)) {
            m_connectButton->setText("断开");
            m_connectionStatus->setText("已连接");
            m_connectionStatus->setStyleSheet("color: green;");

            // 设置数据采集线程的串口
            m_dataThread->setSerialPort(m_serialPort);

            // 更新通信状态指示灯
            updateCommStatusLED(true, false);

            qDebug() << "串口连接成功:" << portName;
            addToHistory(QString("串口连接成功: %1").arg(portName));
        } else {
            qDebug() << "串口连接失败:" << m_serialPort->errorString();
            addToHistory(QString("串口连接失败: %1").arg(m_serialPort->errorString()));
        }
    } else {
        // 断开串口
        m_serialPort->close();
        m_connectButton->setText("连接");
        m_connectionStatus->setText("未连接");
        m_connectionStatus->setStyleSheet("color: red;");

        // 更新通信状态指示灯
        updateCommStatusLED(false, false);

        // 停止数据采集
        if (m_isCollecting) {
            m_dataCollectionButton->setChecked(false);
            onDataCollectionToggled();
        }

        qDebug() << "串口已断开";
        addToHistory("串口已断开");
    }
}
// 处理飞行指令按钮点击事件（使用新的指令编码）
void MainWindow::onFlightCommandClicked()
{
    QPushButton *button = qobject_cast<QPushButton*>(sender());
    if (!button) return;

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

    sendFlightCommand(cmd);
    m_flightStatus->setText(QString("状态: %1指令已发送").arg(cmdName));
    addToHistory(QString("[%1] 发送%2指令").arg(QDateTime::currentDateTime().toString("hh:mm:ss")).arg(cmdName));

    // 激活对应的状态指示灯
    activateFlightLED(cmd);

    qDebug() << "地面控制站：发送飞行指令:" << cmdName << "(0x" << QString::number(static_cast<int>(cmd), 16).toUpper() << ")";
}

void MainWindow::onDataCollectionToggled()
{
    if (m_dataCollectionButton->isChecked()) {
        // 开始数据采集
        if (!m_serialPort || !m_serialPort->isOpen()) {
            m_dataCollectionButton->setChecked(false);
            addToHistory("错误: 请先连接串口");
            return;
        }

        m_isCollecting = true;
        m_dataCollectionButton->setText("停止采集");

        // 清除所有图表数据，重新开始
        clearAllPlots();

        // 设置串口给两个线程
        m_dataThread->setSerialPort(m_serialPort);
        m_transmissionThread->setSerialPort(m_serialPort);

        // 启动数据采集线程（ECU→GS数据接收）
        m_dataThread->startCollection();

        // 启动数据传输线程（GS→ECU指令发送）
        m_transmissionThread->startTransmission();

        // 启动绘图更新定时器
        m_plotUpdateTimer->start();

        // 开始数据记录 - 使用存储线程
        QString fileName = QString("result/sensor_data_%1.csv")
                          .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"));
        m_storageThread->startRecording(fileName);

        qDebug() << "数据采集已开始 - 主线程ID:" << QThread::currentThreadId();
        addToHistory(QString("[%1] 数据采集已开始").arg(QDateTime::currentDateTime().toString("hh:mm:ss")));

    } else {
        // 停止数据采集
        m_isCollecting = false;
        m_dataCollectionButton->setText("开始采集");

        // 停止数据采集线程（ECU→GS数据接收）
        m_dataThread->stopCollection();

        // 停止数据传输线程（GS→ECU指令发送）
        m_transmissionThread->stopTransmission();

        // 停止绘图更新定时器
        m_plotUpdateTimer->stop();

        // 停止数据记录
        m_storageThread->stopRecording();

        qDebug() << "数据采集已停止 - 主线程ID:" << QThread::currentThreadId();
        addToHistory(QString("[%1] 数据采集已停止").arg(QDateTime::currentDateTime().toString("hh:mm:ss")));
    }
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
    // 显示原始数据帧（十六进制格式）- 仅在调试模式下
    QString hexData = data.toHex(' ').toUpper();
    qDebug() << "UI线程接收原始数据:" << hexData << "- 线程ID:" << QThread::currentThreadId();

    // 大幅减少原始数据显示频率，避免界面卡顿
    static int rawUpdateCounter = 0;
    if (++rawUpdateCounter >= 50) { // 从20改为50
        rawUpdateCounter = 0;
        // 异步更新历史显示
        QTimer::singleShot(0, [this, hexData]() {
            addToHistory(QString("[%1] 原始数据: %2").arg(QDateTime::currentDateTime().toString("hh:mm:ss")).arg(hexData));
        });
    }
}

void MainWindow::updatePlots()
{
    // 使用互斥锁保护数据访问，创建数据副本避免长时间锁定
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

    qDebug() << "更新图表 - 数据点数:" << timeDataCopy.size() << "线程ID:" << QThread::currentThreadId();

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

    // 统一重绘所有图表
    m_rpmPlot->replot(QCustomPlot::rpQueuedReplot);
    m_throttlePlot->replot(QCustomPlot::rpQueuedReplot);
    m_temperaturePlot->replot(QCustomPlot::rpQueuedReplot);
    m_pressurePlot->replot(QCustomPlot::rpQueuedReplot);
}
// 发送飞行指令到ECU（使用线程安全的DataTransmissionThread）
void MainWindow::sendFlightCommand(FlightCommand cmd)
{
    if (!m_serialPort || !m_serialPort->isOpen()) {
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

// 清除所有图表数据的函数
void MainWindow::clearAllPlots()
{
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

    // 清除图表显示
    m_rpmPlot->graph(0)->data()->clear();
    m_throttlePlot->graph(0)->data()->clear();
    m_temperaturePlot->graph(0)->data()->clear();
    m_temperaturePlot->graph(1)->data()->clear();
    m_temperaturePlot->graph(2)->data()->clear();
    m_temperaturePlot->graph(3)->data()->clear();
    m_pressurePlot->graph(0)->data()->clear();
    m_pressurePlot->graph(1)->data()->clear();

    // 重绘图表
    m_rpmPlot->replot();
    m_throttlePlot->replot();
    m_temperaturePlot->replot();
    m_pressurePlot->replot();

    qDebug() << "所有图表数据已清除并重绘";
}

// 线程健康监控函数
void MainWindow::monitorThreadHealth()
{
    QStringList threadStatus;

    // 检查数据采集线程状态
    if (m_dataThread) {
        QString status = QString("数据采集线程: %1").arg(m_dataThread->isRunning() ? "运行中" : "已停止");
        threadStatus << status;

        if (m_isCollecting && !m_dataThread->isRunning()) {
            qDebug() << "警告：数据采集应该运行但线程已停止";
            addToHistory("警告：数据采集线程异常停止");
        }
    }

    // 检查数据传输线程状态
    if (m_transmissionThread) {
        QString status = QString("数据传输线程: %1").arg(m_transmissionThread->isRunning() ? "运行中" : "已停止");
        threadStatus << status;

        if (m_isCollecting && !m_transmissionThread->isRunning()) {
            qDebug() << "警告：数据传输应该运行但线程已停止";
            addToHistory("警告：数据传输线程异常停止");
        }
    }

    // 检查数据存储线程状态
    if (m_storageThread) {
        QString status = QString("数据存储线程: %1").arg(m_storageThread->isRunning() ? "运行中" : "已停止");
        threadStatus << status;

        if (m_isCollecting && !m_storageThread->isRunning()) {
            qDebug() << "警告：数据存储应该运行但线程已停止";
            addToHistory("警告：数据存储线程异常停止");
        }
    }

    // 检查内存使用情况
    {
        QMutexLocker locker(&m_dataBufferMutex);
        int totalDataPoints = m_timeData.size();
        if (totalDataPoints > 1500) { // 超过正常限制
            qDebug() << "警告：数据缓冲区过大，当前数据点数:" << totalDataPoints;
        }
    }

    // 每分钟输出一次详细状态
    static int monitorCount = 0;
    if (++monitorCount >= 12) { // 5秒 * 12 = 60秒
        monitorCount = 0;
        qDebug() << "线程健康监控报告:" << threadStatus.join(", ");
        qDebug() << "主线程ID:" << QThread::currentThreadId();
    }
}

void MainWindow::addToHistory(const QString &message)
{
    // 添加消息到历史显示
    m_dataHistory->append(message);

    // 限制历史记录行数，避免内存占用过多
    QTextDocument *doc = m_dataHistory->document();
    if (doc->blockCount() > 1000) {
        QTextCursor cursor = m_dataHistory->textCursor();
        cursor.movePosition(QTextCursor::Start);
        cursor.movePosition(QTextCursor::Down, QTextCursor::KeepAnchor, 100);
        cursor.removeSelectedText();
    }

    // 自动滚动到底部
    m_dataHistory->moveCursor(QTextCursor::End);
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

// 激活飞行状态指示灯（使用新的指令编码）
void MainWindow::activateFlightLED(FlightCommand cmd)
{
    switch (cmd) {
        case CMD_START:         // 0x04 - 启动
            setLEDStatus(m_takeoffLED, true);
            m_takeoffLEDTimer->start(3000); // 3秒后恢复
            qDebug() << "地面控制站：启动指示灯激活";
            break;
        case CMD_STOP:          // 0x00 - 停机
            setLEDStatus(m_landLED, true);
            m_landLEDTimer->start(3000);
            qDebug() << "地面控制站：停机指示灯激活";
            break;
        case CMD_IDLE:          // 0x05 - 怠速
            setLEDStatus(m_hoverLED, true);
            m_hoverLEDTimer->start(3000);
            qDebug() << "地面控制站：怠速指示灯激活";
            break;
        case CMD_FLIGHT:        // 0x08 - 飞行油门控制
            setLEDStatus(m_returnLED, true);
            m_returnLEDTimer->start(3000);
            qDebug() << "地面控制站：飞行指示灯激活";
            break;
    }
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

// LED定时器槽函数（更新为新的指令名称）
void MainWindow::onTakeoffLEDTimeout()
{
    setLEDStatus(m_takeoffLED, false);
    qDebug() << "地面控制站：启动指示灯恢复";
}

void MainWindow::onLandLEDTimeout()
{
    setLEDStatus(m_landLED, false);
    qDebug() << "地面控制站：停机指示灯恢复";
}

void MainWindow::onHoverLEDTimeout()
{
    setLEDStatus(m_hoverLED, false);
    qDebug() << "地面控制站：怠速指示灯恢复";
}

void MainWindow::onReturnLEDTimeout()
{
    setLEDStatus(m_returnLED, false);
    qDebug() << "地面控制站：飞行指示灯恢复";
}

// DataTransmissionThread 实现 - 专门处理GS→ECU指令发送
DataTransmissionThread::DataTransmissionThread(QObject *parent)
    : QThread(parent), m_serialPort(nullptr), m_running(0)
{
    qDebug() << "数据传输线程对象创建 - 主线程ID:" << QThread::currentThreadId();
}

DataTransmissionThread::~DataTransmissionThread()
{
    qDebug() << "数据传输线程析构开始...";
    stopTransmission();
    qDebug() << "数据传输线程对象销毁完成";
}

void DataTransmissionThread::setSerialPort(QSerialPort *port)
{
    QMutexLocker locker(&m_serialMutex);
    m_serialPort = port;
    qDebug() << "数据传输线程：设置串口对象" << (port ? "成功" : "为空") << " - 使用线程安全互斥锁";
}

void DataTransmissionThread::startTransmission()
{
    if (m_running.loadAcquire() == 0 && m_serialPort) {
        m_running.storeRelease(1);
        if (!isRunning()) {
            start();
            qDebug() << "数据传输线程：启动线程 - 使用原子操作确保线程安全";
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

// 线程安全的指令发送接口
void DataTransmissionThread::sendCommand(FlightCommand cmd)
{
    QMutexLocker locker(&m_commandMutex);
    m_commandQueue.enqueue(cmd);
    m_commandAvailable.wakeOne(); // 唤醒发送线程
    qDebug() << "数据传输线程：指令已加入队列 - " << QString::number(static_cast<int>(cmd), 16);
}

void DataTransmissionThread::run()
{
    qDebug() << "数据传输线程启动 - 线程ID:" << QThread::currentThreadId();

    // 定时发送计时器（每1000ms发送一次）
    QElapsedTimer sendTimer;
    sendTimer.start();
    const qint64 sendInterval = 1000; // 1000ms间隔

    FlightCommand lastCommand = CMD_STOP; // 默认停机指令

    while (m_running.loadAcquire() != 0) {
        // 检查是否有新指令
        {
            QMutexLocker locker(&m_commandMutex);
            if (!m_commandQueue.isEmpty()) {
                lastCommand = m_commandQueue.dequeue();
                qDebug() << "数据传输线程：从队列取出指令 - " << QString::number(static_cast<int>(lastCommand), 16);
            }
        }

        // 检查是否到了发送时间
        if (sendTimer.elapsed() >= sendInterval) {
            // 检查串口状态
            QSerialPort *currentPort = nullptr;
            {
                QMutexLocker locker(&m_serialMutex);
                currentPort = m_serialPort;
            }

            if (currentPort && currentPort->isOpen()) {
                // 构建并发送GS→ECU指令帧
                GSToECUFrame frame = buildGSFrame(lastCommand);

                QByteArray data(reinterpret_cast<const char*>(&frame), sizeof(GSToECUFrame));
                qint64 bytesWritten = currentPort->write(data);

                if (bytesWritten == data.size()) {
                    emit commandSent(lastCommand);
                    qDebug() << "数据传输线程：成功发送指令帧 - " << QString::number(static_cast<int>(lastCommand), 16);
                } else {
                    emit transmissionError(QString("指令发送失败，期望%1字节，实际%2字节").arg(data.size()).arg(bytesWritten));
                }
            }

            sendTimer.restart(); // 重置计时器
        }

        // 等待新指令或超时（最多等待100ms）
        {
            QMutexLocker locker(&m_commandMutex);
            if (m_commandQueue.isEmpty() && m_running.loadAcquire() != 0) {
                m_commandAvailable.wait(&m_commandMutex, 100);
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

// 构建GS→ECU指令帧（6字节）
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

    qDebug() << "数据传输线程：构建GS指令帧完成 - 指令:" << QString::number(static_cast<int>(cmd), 16)
             << "，校验和:" << QString::number(frame.checksum, 16);

    return frame;
}

// 包含MOC生成的代码
#include "mainwindow.moc"
