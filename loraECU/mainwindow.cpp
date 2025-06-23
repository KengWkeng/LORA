#include "mainwindow.h"
#include "./ui_mainwindow.h"

// DataTransmissionThread 实现
DataTransmissionThread::DataTransmissionThread(QObject *parent)
    : QThread(parent), m_serialPort(nullptr), m_running(false), m_transmissionInterval(200)
{
    // 初始化默认传感器数据
    memset(&m_currentSensorData, 0, sizeof(SensorData));
    qDebug() << "数据传输线程对象创建 - 主线程ID:" << QThread::currentThreadId();
}

DataTransmissionThread::~DataTransmissionThread()
{
    qDebug() << "数据传输线程析构开始...";

    // 确保线程正确停止
    if (isRunning()) {
        qDebug() << "数据传输线程：强制停止运行中的线程";
        m_running = false;
        if (!wait(3000)) { // 等待最多3秒
            qDebug() << "警告：数据传输线程未能在3秒内正常结束，强制终止";
            terminate();
            wait(1000); // 再等待1秒确保终止
        }
    }

    qDebug() << "数据传输线程对象销毁完成";
}

void DataTransmissionThread::setSerialPort(QSerialPort *port)
{
    QMutexLocker locker(&m_mutex);
    m_serialPort = port;
}

void DataTransmissionThread::startTransmission()
{
    QMutexLocker locker(&m_mutex);
    if (!m_running) {
        m_running = true;
        if (!isRunning()) {
            start();
            qDebug() << "数据传输线程：启动线程 - 线程ID:" << QThread::currentThreadId();
        } else {
            qDebug() << "数据传输线程：线程已在运行";
        }
    }
}

void DataTransmissionThread::stopTransmission()
{
    qDebug() << "数据传输线程：开始停止流程...";

    {
        QMutexLocker locker(&m_mutex);
        m_running = false;
    }

    if (isRunning()) {
        // 使用更安全的线程终止方式
        if (!wait(3000)) { // 等待最多3秒
            qDebug() << "警告：数据传输线程未能在3秒内正常结束，强制终止";
            terminate();
            wait(1000); // 再等待1秒确保终止
        } else {
            qDebug() << "数据传输线程：正常结束";
        }
    }
}

void DataTransmissionThread::setTransmissionInterval(int intervalMs)
{
    QMutexLocker locker(&m_mutex);
    m_transmissionInterval = intervalMs;
}

void DataTransmissionThread::setSensorData(const SensorData &data)
{
    QMutexLocker locker(&m_mutex);
    m_currentSensorData = data;
}

void DataTransmissionThread::run()
{
    qDebug() << "数据传输线程启动 - 线程ID:" << QThread::currentThreadId();

    int consecutiveErrors = 0;
    const int maxConsecutiveErrors = 10;

    // 性能监控变量
    QElapsedTimer performanceTimer;
    performanceTimer.start();
    int totalFramesSent = 0;
    int totalCommandsReceived = 0;

    while (m_running) {
        // 检查线程是否应该停止
        {
            QMutexLocker locker(&m_mutex);
            if (!m_running) break;
        }

        try {
            // 发送传感器数据（专门负责ECU→GS数据发送）
            sendSensorData();

            // 重置错误计数
            consecutiveErrors = 0;
        } catch (const std::exception &e) {
            qDebug() << "数据传输线程异常:" << e.what();
            consecutiveErrors++;
            if (consecutiveErrors >= maxConsecutiveErrors) {
                qDebug() << "数据传输线程：连续错误过多，暂停1秒";
                msleep(1000);
                consecutiveErrors = 0;
            }
        }

        // 等待指定间隔
        int interval;
        {
            QMutexLocker locker(&m_mutex);
            interval = m_transmissionInterval;
        }
        msleep(interval);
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
    qDebug() << "数据传输线程：计算校验和，数据长度" << length << "，和值" << sum << "，低8位" << (sum & 0xFF);
    return static_cast<quint8>(sum & 0xFF); // 返回低8位
}

// 构建ECU→GS数据帧（17字节）
ECUToGSFrame DataTransmissionThread::buildECUFrame(const SensorData &data)
{
    ECUToGSFrame frame;

    // 设置同步字节
    frame.sync1 = 0x7F;
    frame.sync2 = 0x7F;

    // 转速数据（16位，低字节在前）
    frame.rpmLow = static_cast<quint8>(data.engineRPM & 0xFF);
    frame.rpmHigh = static_cast<quint8>((data.engineRPM >> 8) & 0xFF);

    // 节气门开度（16位，低字节在前）
    frame.throttleLow = static_cast<quint8>(data.throttlePos & 0xFF);
    frame.throttleHigh = static_cast<quint8>((data.throttlePos >> 8) & 0xFF);

    // 温度数据（需要根据协议规范进行转换）
    frame.cylinderTemp = static_cast<quint8>(qMax(0, qMin(255, data.cylinderTemp - 40))); // 缸温：发送值 = 实际值 - 40
    frame.exhaustTemp = static_cast<quint8>(qMax(0, qMin(255, data.exhaustTemp * 5)));    // 排温：发送值 = 实际值 × 5
    frame.rotorTemp = static_cast<quint8>(qMax(0, qMin(255, data.rotorTemp - 40)));       // 转子温度：发送值 = 实际值 - 40
    frame.intakeTemp = static_cast<quint8>(qMax(0, qMin(255, data.intakeTemp - 40)));     // 进气温度：发送值 = 实际值 - 40

    // 压力数据
    frame.fuelPressureLow = static_cast<quint8>(data.fuelPressure & 0xFF);
    frame.fuelPressureHigh = static_cast<quint8>((data.fuelPressure >> 8) & 0xFF);
    frame.intakePressure = static_cast<quint8>(qMax(0, qMin(255, static_cast<int>(data.intakePressure))));

    // 飞行指令状态
    frame.flightCommand = static_cast<quint8>(data.currentCommand);

    // 设置结束标记
    frame.endMarker1 = 0x0D;
    frame.endMarker2 = 0x0A;

    // 计算校验和（0~12字节的和）
    frame.checksum = calculateChecksum(reinterpret_cast<const quint8*>(&frame), 13);

    qDebug() << "数据传输线程：构建ECU数据帧完成 - 转速:" << data.engineRPM
             << "RPM，节气门:" << data.throttlePos << "%，缸温:" << data.cylinderTemp
             << "°C，校验和:" << QString::number(frame.checksum, 16);

    return frame;
}

// 发送传感器数据（使用ECU→GS 17字节帧格式）
void DataTransmissionThread::sendSensorData()
{
    if (!m_serialPort || !m_serialPort->isOpen()) {
        return;
    }

    // 获取当前传感器数据
    SensorData currentData;
    {
        QMutexLocker locker(&m_mutex);
        currentData = m_currentSensorData;
        currentData.timestamp = QDateTime::currentMSecsSinceEpoch();
    }

    // 构建ECU数据帧
    ECUToGSFrame frame = buildECUFrame(currentData);

    // 发送数据
    QByteArray data(reinterpret_cast<const char*>(&frame), sizeof(ECUToGSFrame));
    qint64 bytesWritten = m_serialPort->write(data);

    if (bytesWritten == data.size()) {
        emit rawDataTransmitted(data);

        // 显示原始帧数据用于调试
        QString hexData;
        for (int i = 0; i < data.size(); i++) {
            hexData += QString("%1 ").arg(static_cast<quint8>(data[i]), 2, 16, QChar('0')).toUpper();
        }
        qDebug() << "数据传输线程：发送ECU数据帧成功，字节数:" << bytesWritten << "，原始数据:" << hexData;

    } else {
        qDebug() << "数据传输线程：发送失败，期望" << data.size() << "字节，实际发送" << bytesWritten << "字节";
    }
}

// DataReceiveThread 实现 - 专门处理GS→ECU指令接收
DataReceiveThread::DataReceiveThread(QObject *parent)
    : QThread(parent), m_serialPort(nullptr), m_running(0),
      m_totalBytesReceived(0), m_totalFramesReceived(0), m_totalFrameErrors(0)
{
    qDebug() << "数据接收线程对象创建 - 主线程ID:" << QThread::currentThreadId();
}

DataReceiveThread::~DataReceiveThread()
{
    qDebug() << "数据接收线程析构开始...";
    stopReceiving();
    qDebug() << "数据接收线程对象销毁完成";
}

void DataReceiveThread::setSerialPort(QSerialPort *port)
{
    QMutexLocker locker(&m_serialMutex);
    m_serialPort = port;
    qDebug() << "数据接收线程：设置串口对象" << (port ? "成功" : "为空") << " - 使用线程安全互斥锁";
}

void DataReceiveThread::startReceiving()
{
    if (m_running.loadAcquire() == 0 && m_serialPort) {
        m_running.storeRelease(1);
        if (!isRunning()) {
            start();
            qDebug() << "数据接收线程：启动线程 - 使用原子操作确保线程安全";
        } else {
            qDebug() << "数据接收线程：线程已在运行";
        }
    }
}

void DataReceiveThread::stopReceiving()
{
    qDebug() << "数据接收线程：开始停止流程 - 使用原子操作设置停止标志";

    m_running.storeRelease(0); // 原子操作设置停止标志

    if (isRunning()) {
        if (!wait(3000)) {
            qDebug() << "警告：数据接收线程未能在3秒内正常结束，强制终止";
            terminate();
            wait(1000);
        } else {
            qDebug() << "数据接收线程：正常结束";
        }
    }
}

void DataReceiveThread::run()
{
    qDebug() << "数据接收线程启动 - 线程ID:" << QThread::currentThreadId();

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
            msleep(10); // 串口未连接，短暂休眠
            continue;
        }

        // 检查是否有可用数据，提高实时性
        if (currentPort->bytesAvailable() > 0 || currentPort->waitForReadyRead(5)) {
            QByteArray newData = currentPort->readAll();

            if (newData.size() > 0) {
                // 更新性能统计
                m_totalBytesReceived.fetchAndAddRelaxed(newData.size());

                // 将新数据追加到接收缓冲区
                m_receiveBuffer.append(newData);

                // 显示接收到的原始数据（十六进制格式）
                QString hexData;
                for (int i = 0; i < newData.size(); i++) {
                    hexData += QString("%1 ").arg(static_cast<quint8>(newData[i]), 2, 16, QChar('0')).toUpper();
                }
                qDebug() << "ECU接收线程：接收到" << newData.size() << "字节新数据，原始数据:" << hexData;
                qDebug() << "ECU接收线程：当前缓冲区总大小:" << m_receiveBuffer.size() << "字节";
                qDebug() << "ECU接收线程：累计接收字节数:" << m_totalBytesReceived.loadAcquire();

                // 处理缓冲区中的数据帧
                processReceiveBuffer();
            }
        }

        // 短暂休眠，避免过度占用CPU
        msleep(1);
    }

    qDebug() << "数据接收线程结束 - 线程ID:" << QThread::currentThreadId();
}

// 计算校验和 - 使用数据之和的低8位（符合实际协议规范）
quint8 DataReceiveThread::calculateChecksum(const quint8 *data, int length)
{
    quint16 sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    return static_cast<quint8>(sum & 0xFF);
}

// 解析GS→ECU指令帧（6字节）
bool DataReceiveThread::parseGSFrame(const QByteArray &data, FlightCommand &cmd)
{
    if (data.size() < sizeof(GSToECUFrame)) {
        return false;
    }

    GSToECUFrame frame;
    memcpy(&frame, data.constData(), sizeof(GSToECUFrame));

    // 验证同步字节
    if (frame.sync1 != 0x9F || frame.sync2 != 0x9F) {
        qDebug() << "ECU接收线程：GS指令帧同步字节验证失败，期望0x9F 0x9F，实际"
                 << QString::number(frame.sync1, 16) << QString::number(frame.sync2, 16);
        return false;
    }

    // 验证结束标记
    if (frame.endMarker1 != 0x0D || frame.endMarker2 != 0x0A) {
        qDebug() << "ECU接收线程：GS指令帧结束标记验证失败，期望0x0D 0x0A，实际"
                 << QString::number(frame.endMarker1, 16) << QString::number(frame.endMarker2, 16);
        return false;
    }

    // 计算并验证校验和（0~2字节的和）
    quint8 calculatedChecksum = calculateChecksum(
        reinterpret_cast<const quint8*>(&frame), 3
    );

    if (calculatedChecksum != frame.checksum) {
        qDebug() << "ECU接收线程：GS指令帧校验和验证失败，期望" << QString::number(frame.checksum, 16)
                 << "，计算得到" << QString::number(calculatedChecksum, 16);
        return false;
    }

    // 解析飞行指令
    cmd = static_cast<FlightCommand>(frame.flightCommand);
    qDebug() << "ECU接收线程：成功解析GS指令帧，指令值:" << QString::number(frame.flightCommand, 16);

    return true;
}

// 处理接收缓冲区中的GS→ECU指令帧
void DataReceiveThread::processReceiveBuffer()
{
    const int frameSize = sizeof(GSToECUFrame); // 6字节

    while (m_receiveBuffer.size() >= frameSize) {
        // 查找GS→ECU指令帧的同步字节（0x9F 0x9F）
        int syncIndex = -1;
        for (int i = 0; i <= m_receiveBuffer.size() - 2; i++) {
            if (static_cast<quint8>(m_receiveBuffer[i]) == 0x9F &&
                static_cast<quint8>(m_receiveBuffer[i + 1]) == 0x9F) {
                syncIndex = i;
                qDebug() << "ECU接收线程：找到GS指令同步字节，位置" << syncIndex;
                break;
            }
        }

        if (syncIndex == -1) {
            // 没有找到同步字节，清空缓冲区
            qDebug() << "ECU接收线程：未找到GS指令同步字节，清空" << m_receiveBuffer.size() << "字节缓冲区";
            m_receiveBuffer.clear();
            break;
        }

        // 移除同步字节之前的无效数据
        if (syncIndex > 0) {
            m_receiveBuffer = m_receiveBuffer.mid(syncIndex);
            qDebug() << "ECU接收线程：移除" << syncIndex << "字节无效数据，剩余" << m_receiveBuffer.size() << "字节";
        }

        // 检查是否有完整的GS指令帧
        if (m_receiveBuffer.size() < frameSize) {
            qDebug() << "ECU接收线程：数据不足，需要" << frameSize << "字节，当前" << m_receiveBuffer.size() << "字节，等待更多数据";
            break;
        }

        // 提取GS指令帧
        QByteArray frameData = m_receiveBuffer.left(frameSize);
        FlightCommand cmd;

        if (parseGSFrame(frameData, cmd)) {
            // 更新成功统计
            m_totalFramesReceived.fetchAndAddRelaxed(1);

            qDebug() << "ECU接收线程：成功解析GS指令帧，指令:" << QString::number(static_cast<int>(cmd), 16);
            qDebug() << "ECU接收线程：累计成功接收帧数:" << m_totalFramesReceived.loadAcquire();
            emit commandReceived(cmd);

            // 移除已处理的完整帧
            m_receiveBuffer = m_receiveBuffer.mid(frameSize);
            qDebug() << "ECU接收线程：成功处理GS指令帧，剩余缓冲区" << m_receiveBuffer.size() << "字节";
        } else {
            // 更新错误统计
            m_totalFrameErrors.fetchAndAddRelaxed(1);

            // 帧验证失败，移除第一个字节继续查找
            m_receiveBuffer = m_receiveBuffer.mid(1);
            qDebug() << "ECU接收线程：GS指令帧验证失败，移除1字节继续查找";
            qDebug() << "ECU接收线程：累计帧错误数:" << m_totalFrameErrors.loadAcquire();
        }
    }
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_serialPort(nullptr)
    , m_isTransmitting(false)
    , m_dataThread(nullptr)
    , m_waveformTime(0.0)
    , m_waveformType(WAVE_SINE)
    , m_waveformFrequency(0.1)
    , m_waveformAmplitude(50)
    , m_waveformOffset(50)
    , m_currentFlightCommand(CMD_STOP) // 初始状态为停机
{
    ui->setupUi(this);

    // 设置窗口标题
    setWindowTitle("LORA ECU模拟器 - ECU Simulator");

    // 初始化传感器数据
    memset(&m_currentData, 0, sizeof(SensorData));
    m_currentData.engineRPM = 1000;
    m_currentData.throttlePos = 20;
    m_currentData.cylinderTemp = 800;  // 80.0°C * 10
    m_currentData.exhaustTemp = 1200;  // 120.0°C * 10
    m_currentData.rotorTemp = 600;     // 60.0°C * 10
    m_currentData.intakeTemp = 300;    // 30.0°C * 10
    m_currentData.fuelPressure = 350;  // 35.0kPa * 10
    m_currentData.intakePressure = 1000; // 100.0kPa * 10

    // 初始化组件
    setupUI();
    setupSerialPort();
    setupPlots();
    setupStatusLEDs();

    // 创建数据传输线程（ECU→GS数据发送）
    m_dataThread = new DataTransmissionThread(this);
    // 使用队列连接确保跨线程安全
    connect(m_dataThread, &DataTransmissionThread::rawDataTransmitted,
            this, &MainWindow::onRawDataTransmitted, Qt::QueuedConnection);

    // 连接数据发送信号，用于激活发送LED
    connect(m_dataThread, &DataTransmissionThread::rawDataTransmitted,
            this, [this](const QByteArray &data) {
                // 激活发送LED，显示当前发送的飞行指令状态
                activateSentFlightLED(m_currentData.currentCommand);
                // 更新发送指令记录
                updateCommandRecord(m_currentData.currentCommand, false);
            }, Qt::QueuedConnection);

    // 创建数据接收线程（GS→ECU指令接收）
    m_receiveThread = new DataReceiveThread(this);
    // 使用队列连接确保跨线程安全
    connect(m_receiveThread, &DataReceiveThread::commandReceived,
            this, &MainWindow::onCommandReceived, Qt::QueuedConnection);
    connect(m_receiveThread, &DataReceiveThread::receiveError,
            this, [this](const QString &error) {
                qDebug() << "ECU模拟器：接收错误 - " << error;
                addToHistory(QString("接收错误: %1").arg(error));
            }, Qt::QueuedConnection);

    // 创建定时器
    m_dataUpdateTimer = new QTimer(this);
    connect(m_dataUpdateTimer, &QTimer::timeout, this, &MainWindow::updateSensorData);
    m_dataUpdateTimer->setInterval(100); // 100ms更新间隔

    m_plotUpdateTimer = new QTimer(this);
    connect(m_plotUpdateTimer, &QTimer::timeout, this, &MainWindow::updatePlots);
    m_plotUpdateTimer->setInterval(200); // 200ms绘图更新间隔

    // 创建线程健康监控定时器
    m_threadMonitorTimer = new QTimer(this);
    connect(m_threadMonitorTimer, &QTimer::timeout, this, &MainWindow::monitorThreadHealth);
    m_threadMonitorTimer->setInterval(5000); // 每5秒检查一次线程健康状态

    // 启动绘图更新定时器和线程监控定时器
    // 注意：数据更新定时器只在开始传输时启动，不在初始化时启动
    m_plotUpdateTimer->start();
    m_threadMonitorTimer->start();

    qDebug() << "ECU模拟器：计时器初始化完成，数据更新定时器将在开始传输时启动";

    // 设置窗口为全屏模式
    showMaximized();

    qDebug() << "ECU模拟器初始化完成";
    qDebug() << "窗口尺寸:" << size();
}

MainWindow::~MainWindow()
{
    qDebug() << "开始关闭ECU模拟器，进行线程安全清理...";

    // 停止数据传输线程 - 增强版本
    if (m_dataThread) {
        qDebug() << "停止数据传输线程...";
        m_dataThread->stopTransmission();
        // 等待线程结束，但设置超时避免无限等待
        if (!m_dataThread->wait(3000)) {
            qDebug() << "警告：数据传输线程未能在3秒内正常结束";
            m_dataThread->terminate();
            m_dataThread->wait(1000);
        }
    }

    // 停止数据接收线程 - 增强版本
    if (m_receiveThread) {
        qDebug() << "停止数据接收线程...";
        m_receiveThread->stopReceiving();
        // 等待线程结束，但设置超时避免无限等待
        if (!m_receiveThread->wait(3000)) {
            qDebug() << "警告：数据接收线程未能在3秒内正常结束";
            m_receiveThread->terminate();
            m_receiveThread->wait(1000);
        }
    }

    // 关闭串口
    if (m_serialPort && m_serialPort->isOpen()) {
        qDebug() << "关闭串口连接...";
        m_serialPort->close();
    }

    delete ui;
    qDebug() << "ECU模拟器已安全关闭，所有线程已停止";
}
void MainWindow::setupUI()
{
    // 创建中央窗口部件
    QWidget *centralWidget = new QWidget(this);
    setCentralWidget(centralWidget);

    // 主布局
    QVBoxLayout *mainLayout = new QVBoxLayout(centralWidget);

    // 顶部控制区域 - 修复布局，适应更多的LED组件和指令记录
    QWidget *topControlWidget = new QWidget(this);
    topControlWidget->setMinimumHeight(350); // 进一步增加最小高度以适应所有新增组件
    topControlWidget->setMaximumHeight(400); // 进一步增加最大高度
    topControlWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed); // 固定高度策略
    QVBoxLayout *topControlLayout = new QVBoxLayout(topControlWidget);
    topControlLayout->setSpacing(8); // 增加间距
    topControlLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    // 串口配置区域 - 修复布局问题，确保所有组件默认可见
    QGroupBox *serialGroup = new QGroupBox("串口配置", this);
    serialGroup->setMinimumHeight(130); // 增加最小高度以容纳两行组件
    serialGroup->setMaximumHeight(160); // 增加最大高度
    serialGroup->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed); // 固定高度策略
    QGridLayout *serialLayout = new QGridLayout(serialGroup);
    serialLayout->setSpacing(8); // 增加间距
    serialLayout->setContentsMargins(10, 10, 10, 10); // 增加边距
    serialLayout->setVerticalSpacing(10); // 设置垂直间距

    serialLayout->addWidget(new QLabel("串口:", this), 0, 0);
    m_portComboBox = new QComboBox(this);
    m_portComboBox->setMinimumWidth(120);
    m_portComboBox->setMaximumWidth(150);
    serialLayout->addWidget(m_portComboBox, 0, 1);

    serialLayout->addWidget(new QLabel("波特率:", this), 0, 2);
    m_baudRateComboBox = new QComboBox(this);
    m_baudRateComboBox->addItems({"9600", "19200", "38400", "57600", "115200"});
    m_baudRateComboBox->setCurrentText("115200");
    m_baudRateComboBox->setMinimumWidth(80);
    m_baudRateComboBox->setMaximumWidth(100);
    serialLayout->addWidget(m_baudRateComboBox, 0, 3);

    serialLayout->addWidget(new QLabel("数据位:", this), 0, 4);
    m_dataBitsComboBox = new QComboBox(this);
    m_dataBitsComboBox->addItems({"5", "6", "7", "8"});
    m_dataBitsComboBox->setCurrentText("8");
    m_dataBitsComboBox->setMinimumWidth(50);
    m_dataBitsComboBox->setMaximumWidth(70);
    serialLayout->addWidget(m_dataBitsComboBox, 0, 5);

    serialLayout->addWidget(new QLabel("校验位:", this), 1, 0);
    m_parityComboBox = new QComboBox(this);
    m_parityComboBox->addItems({"无", "奇校验", "偶校验"});
    m_parityComboBox->setMinimumWidth(80);
    m_parityComboBox->setMaximumWidth(100);
    serialLayout->addWidget(m_parityComboBox, 1, 1);

    serialLayout->addWidget(new QLabel("停止位:", this), 1, 2);
    m_stopBitsComboBox = new QComboBox(this);
    m_stopBitsComboBox->addItems({"1", "2"});
    m_stopBitsComboBox->setMinimumWidth(50);
    m_stopBitsComboBox->setMaximumWidth(70);
    serialLayout->addWidget(m_stopBitsComboBox, 1, 3);

    m_connectButton = new QPushButton("连接", this);
    m_connectButton->setMinimumWidth(70);
    m_connectButton->setMaximumWidth(90);
    serialLayout->addWidget(m_connectButton, 1, 4);

    m_connectionStatus = new QLabel("未连接", this);
    m_connectionStatus->setStyleSheet("color: red;");
    serialLayout->addWidget(m_connectionStatus, 1, 5);

    topControlLayout->addWidget(serialGroup);

    // 接收状态指示灯区域
    QGroupBox *rxStatusLEDGroup = new QGroupBox("接收状态指示", this);
    rxStatusLEDGroup->setMinimumHeight(60);
    rxStatusLEDGroup->setMaximumHeight(80);
    QHBoxLayout *rxStatusLEDLayout = new QHBoxLayout(rxStatusLEDGroup);
    rxStatusLEDLayout->setSpacing(15);
    rxStatusLEDLayout->setContentsMargins(10, 10, 10, 10);

    // 创建接收状态指示灯
    m_takeoffLED = new QLabel(this);
    m_landLED = new QLabel(this);
    m_hoverLED = new QLabel(this);
    m_returnLED = new QLabel(this);
    m_transmissionLED = new QLabel(this);
    m_rxBlinkLED = new QLabel(this);

    // 添加接收指示灯和标签
    rxStatusLEDLayout->addWidget(new QLabel("接收-启动:", this));
    rxStatusLEDLayout->addWidget(m_takeoffLED);
    rxStatusLEDLayout->addWidget(new QLabel("停机:", this));
    rxStatusLEDLayout->addWidget(m_landLED);
    rxStatusLEDLayout->addWidget(new QLabel("怠速:", this));
    rxStatusLEDLayout->addWidget(m_hoverLED);
    rxStatusLEDLayout->addWidget(new QLabel("飞行:", this));
    rxStatusLEDLayout->addWidget(m_returnLED);
    rxStatusLEDLayout->addWidget(new QLabel("通信:", this));
    rxStatusLEDLayout->addWidget(m_transmissionLED);
    rxStatusLEDLayout->addWidget(new QLabel("接收闪烁:", this));
    rxStatusLEDLayout->addWidget(m_rxBlinkLED);
    rxStatusLEDLayout->addStretch();

    topControlLayout->addWidget(rxStatusLEDGroup);

    // 发送状态指示灯区域（新增）
    QGroupBox *txStatusLEDGroup = new QGroupBox("发送状态指示", this);
    txStatusLEDGroup->setMinimumHeight(60);
    txStatusLEDGroup->setMaximumHeight(80);
    QHBoxLayout *txStatusLEDLayout = new QHBoxLayout(txStatusLEDGroup);
    txStatusLEDLayout->setSpacing(15);
    txStatusLEDLayout->setContentsMargins(10, 10, 10, 10);

    // 创建发送状态指示灯
    m_txTakeoffLED = new QLabel(this);
    m_txLandLED = new QLabel(this);
    m_txHoverLED = new QLabel(this);
    m_txReturnLED = new QLabel(this);

    // 添加发送指示灯和标签
    txStatusLEDLayout->addWidget(new QLabel("发送-启动:", this));
    txStatusLEDLayout->addWidget(m_txTakeoffLED);
    txStatusLEDLayout->addWidget(new QLabel("停机:", this));
    txStatusLEDLayout->addWidget(m_txLandLED);
    txStatusLEDLayout->addWidget(new QLabel("怠速:", this));
    txStatusLEDLayout->addWidget(m_txHoverLED);
    txStatusLEDLayout->addWidget(new QLabel("飞行:", this));
    txStatusLEDLayout->addWidget(m_txReturnLED);
    txStatusLEDLayout->addStretch();

    topControlLayout->addWidget(txStatusLEDGroup);

    // 指令记录标签区域（新增）
    QGroupBox *commandRecordGroup = new QGroupBox("指令记录", this);
    commandRecordGroup->setMinimumHeight(50);
    commandRecordGroup->setMaximumHeight(70);
    QVBoxLayout *commandRecordLayout = new QVBoxLayout(commandRecordGroup);
    commandRecordLayout->setSpacing(5);
    commandRecordLayout->setContentsMargins(10, 5, 10, 5);

    m_lastReceivedCommandLabel = new QLabel("最后接收: 无", this);
    m_lastReceivedCommandLabel->setStyleSheet("font-size: 9pt; color: #0066CC;");
    m_lastSentCommandLabel = new QLabel("最后发送: 无", this);
    m_lastSentCommandLabel->setStyleSheet("font-size: 9pt; color: #009900;");

    commandRecordLayout->addWidget(m_lastReceivedCommandLabel);
    commandRecordLayout->addWidget(m_lastSentCommandLabel);

    topControlLayout->addWidget(commandRecordGroup);

    // 操作模式和传输控制区域 - 合并到一行
    QHBoxLayout *modeTransmissionLayout = new QHBoxLayout();

    // 操作模式区域
    QGroupBox *modeGroup = new QGroupBox("操作模式", this);
    modeGroup->setMinimumHeight(60);
    modeGroup->setMaximumHeight(80);
    QHBoxLayout *modeLayout = new QHBoxLayout(modeGroup);
    modeLayout->setSpacing(10);
    modeLayout->setContentsMargins(10, 10, 10, 10);

    m_manualModeRadio = new QRadioButton("手动控制", this);
    m_autoModeRadio = new QRadioButton("自动传输", this);
    m_manualModeRadio->setChecked(true);

    m_modeButtonGroup = new QButtonGroup(this);
    m_modeButtonGroup->addButton(m_manualModeRadio, 0);
    m_modeButtonGroup->addButton(m_autoModeRadio, 1);

    modeLayout->addWidget(m_manualModeRadio);
    modeLayout->addWidget(m_autoModeRadio);
    modeLayout->addStretch();

    // 传输控制区域
    QGroupBox *transmissionGroup = new QGroupBox("数据传输控制", this);
    transmissionGroup->setMinimumHeight(60);
    transmissionGroup->setMaximumHeight(80);
    QHBoxLayout *transmissionLayout = new QHBoxLayout(transmissionGroup);
    transmissionLayout->setSpacing(10);
    transmissionLayout->setContentsMargins(10, 10, 10, 10);

    m_transmissionButton = new QPushButton("开始传输", this);
    m_transmissionButton->setCheckable(true);
    m_transmissionButton->setMinimumWidth(90);
    m_transmissionButton->setMaximumWidth(120);
    transmissionLayout->addWidget(m_transmissionButton);

    transmissionLayout->addWidget(new QLabel("间隔:", this));
    m_intervalSpinBox = new QSpinBox(this);
    m_intervalSpinBox->setRange(50, 2000);
    m_intervalSpinBox->setValue(50); // 设置为50ms以符合协议要求（ECU每50ms发送数据）
    m_intervalSpinBox->setSuffix(" ms");
    m_intervalSpinBox->setMinimumWidth(80);
    m_intervalSpinBox->setMaximumWidth(100);
    transmissionLayout->addWidget(m_intervalSpinBox);

    m_flightStatus = new QLabel("状态: 待机", this);
    transmissionLayout->addWidget(m_flightStatus);
    transmissionLayout->addStretch();

    // 将两个组添加到水平布局
    modeTransmissionLayout->addWidget(modeGroup, 1);
    modeTransmissionLayout->addWidget(transmissionGroup, 1);

    topControlLayout->addLayout(modeTransmissionLayout);
    mainLayout->addWidget(topControlWidget);

    // 创建水平布局用于控制面板和图表
    QHBoxLayout *contentLayout = new QHBoxLayout();

    // 左侧控制面板 - 修复尺寸
    QWidget *controlWidget = new QWidget(this);
    controlWidget->setMinimumWidth(320); // 增加最小宽度
    controlWidget->setMaximumWidth(350); // 增加最大宽度
    QVBoxLayout *controlLayout = new QVBoxLayout(controlWidget);
    controlLayout->setSpacing(8); // 增加间距
    controlLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    // 手动控制区域 - 修复布局
    QGroupBox *manualGroup = new QGroupBox("手动控制", this);
    QFormLayout *manualLayout = new QFormLayout(manualGroup);
    manualLayout->setSpacing(6); // 增加间距
    manualLayout->setContentsMargins(10, 10, 10, 10); // 增加边距
    manualLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    // 转速控制
    m_rpmSlider = new QSlider(Qt::Horizontal, this);
    m_rpmSlider->setRange(0, 8000);
    m_rpmSlider->setValue(1000);
    m_rpmLabel = new QLabel("1000 RPM", this);
    m_rpmLabel->setMinimumWidth(80); // 增加标签宽度
    m_rpmLabel->setFont(QFont("Arial", 9)); // 稍微增大字体
    QHBoxLayout *rpmLayout = new QHBoxLayout();
    rpmLayout->setSpacing(8); // 增加间距
    rpmLayout->addWidget(m_rpmSlider);
    rpmLayout->addWidget(m_rpmLabel);
    manualLayout->addRow("转速:", rpmLayout);

    // 创建滑块控制函数
    auto createSliderControl = [&](QSlider*& slider, QLabel*& label, int min, int max, int value, const QString& suffix) {
        slider = new QSlider(Qt::Horizontal, this);
        slider->setRange(min, max);
        slider->setValue(value);
        label = new QLabel(QString::number(value) + suffix, this);
        label->setMinimumWidth(80); // 增加标签宽度
        label->setFont(QFont("Arial", 9)); // 稍微增大字体
        QHBoxLayout *layout = new QHBoxLayout();
        layout->setSpacing(8); // 增加间距
        layout->addWidget(slider);
        layout->addWidget(label);
        return layout;
    };

    // 节气门控制
    manualLayout->addRow("节气门:", createSliderControl(m_throttleSlider, m_throttleLabel, 0, 100, 20, " %"));

    // 缸温控制
    manualLayout->addRow("缸温:", createSliderControl(m_cylinderTempSlider, m_cylinderTempLabel, 200, 1500, 800, " °C"));

    // 排温控制
    manualLayout->addRow("排温:", createSliderControl(m_exhaustTempSlider, m_exhaustTempLabel, 300, 2000, 1200, " °C"));

    // 转子温度控制
    manualLayout->addRow("转子温度:", createSliderControl(m_rotorTempSlider, m_rotorTempLabel, 200, 1200, 600, " °C"));

    // 进气温度控制
    manualLayout->addRow("进气温度:", createSliderControl(m_intakeTempSlider, m_intakeTempLabel, 100, 800, 300, " °C"));

    // 燃油压力控制
    manualLayout->addRow("燃油压力:", createSliderControl(m_fuelPressureSlider, m_fuelPressureLabel, 100, 800, 350, " kPa"));

    // 进气压力控制
    manualLayout->addRow("进气压力:", createSliderControl(m_intakePressureSlider, m_intakePressureLabel, 800, 1200, 1000, " kPa"));

    controlLayout->addWidget(manualGroup);

    // 自动模式控制区域 - 修复布局
    QGroupBox *autoGroup = new QGroupBox("自动模式控制", this);
    QFormLayout *autoLayout = new QFormLayout(autoGroup);
    autoLayout->setSpacing(8); // 增加间距
    autoLayout->setContentsMargins(10, 10, 10, 10); // 增加边距
    autoLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_waveformTypeCombo = new QComboBox(this);
    m_waveformTypeCombo->addItems({"正弦波", "三角波"});
    m_waveformTypeCombo->setMinimumWidth(100);
    m_waveformTypeCombo->setMaximumWidth(120);
    autoLayout->addRow("波形:", m_waveformTypeCombo);

    // 频率控制 - 扩大调节范围，支持更大的频率变化
    m_frequencySpinBox = new QDoubleSpinBox(this);
    m_frequencySpinBox->setRange(0.001, 10.0); // 从0.001Hz到10Hz，扩大范围
    m_frequencySpinBox->setSingleStep(0.1); // 增大步长，便于快速调节
    m_frequencySpinBox->setDecimals(3); // 支持3位小数精度
    m_frequencySpinBox->setValue(0.1);
    m_frequencySpinBox->setSuffix(" Hz");
    m_frequencySpinBox->setMinimumWidth(100);
    m_frequencySpinBox->setMaximumWidth(120);
    autoLayout->addRow("频率:", m_frequencySpinBox);

    // 幅度控制 - 扩大调节范围，支持更大的幅度变化
    m_amplitudeSpinBox = new QSpinBox(this);
    m_amplitudeSpinBox->setRange(1, 200); // 从1%到200%，扩大范围
    m_amplitudeSpinBox->setSingleStep(5); // 增大步长，便于快速调节
    m_amplitudeSpinBox->setValue(50);
    m_amplitudeSpinBox->setSuffix(" %");
    m_amplitudeSpinBox->setMinimumWidth(100);
    m_amplitudeSpinBox->setMaximumWidth(120);
    autoLayout->addRow("幅度:", m_amplitudeSpinBox);

    // 偏移控制 - 扩大调节范围，支持负偏移和更大的正偏移
    m_offsetSpinBox = new QSpinBox(this);
    m_offsetSpinBox->setRange(-100, 200); // 从-100%到200%，支持负偏移
    m_offsetSpinBox->setSingleStep(5); // 增大步长，便于快速调节
    m_offsetSpinBox->setValue(50);
    m_offsetSpinBox->setSuffix(" %");
    m_offsetSpinBox->setMinimumWidth(100);
    m_offsetSpinBox->setMaximumWidth(120);
    autoLayout->addRow("偏移:", m_offsetSpinBox);

    controlLayout->addWidget(autoGroup);

    contentLayout->addWidget(controlWidget);

    // 右侧图表和状态区域
    QVBoxLayout *rightLayout = new QVBoxLayout();

    // 图表区域 - 占用主要空间
    QGroupBox *plotGroup = new QGroupBox("实时数据图表", this);
    plotGroup->setMinimumHeight(400); // 减少最小高度避免挤压
    QGridLayout *plotLayout = new QGridLayout(plotGroup);
    plotLayout->setSpacing(12); // 增加图表间距
    plotLayout->setContentsMargins(15, 15, 15, 15); // 增加边距

    // 创建四个图表
    m_rpmPlot = new QCustomPlot(this);
    m_throttlePlot = new QCustomPlot(this);
    m_temperaturePlot = new QCustomPlot(this);
    m_pressurePlot = new QCustomPlot(this);

    // 设置图表最小尺寸
    m_rpmPlot->setMinimumSize(300, 180);
    m_throttlePlot->setMinimumSize(300, 180);
    m_temperaturePlot->setMinimumSize(300, 180);
    m_pressurePlot->setMinimumSize(300, 180);

    plotLayout->addWidget(m_rpmPlot, 0, 0);
    plotLayout->addWidget(m_throttlePlot, 0, 1);
    plotLayout->addWidget(m_temperaturePlot, 1, 0);
    plotLayout->addWidget(m_pressurePlot, 1, 1);

    // 设置列和行的拉伸因子，使图表均匀分布
    plotLayout->setColumnStretch(0, 1);
    plotLayout->setColumnStretch(1, 1);
    plotLayout->setRowStretch(0, 1);
    plotLayout->setRowStretch(1, 1);

    rightLayout->addWidget(plotGroup, 3); // 给图表区域更大的拉伸因子

    // 历史数据显示区域 - 修复布局
    QGroupBox *historyGroup = new QGroupBox("传输历史", this);
    historyGroup->setMinimumHeight(100); // 设置最小高度
    historyGroup->setMaximumHeight(130); // 增加最大高度
    QVBoxLayout *historyLayout = new QVBoxLayout(historyGroup);
    historyLayout->setSpacing(5); // 增加间距
    historyLayout->setContentsMargins(10, 10, 10, 10); // 增加边距

    m_dataHistory = new QTextEdit(this);
    m_dataHistory->setMinimumHeight(70); // 设置最小高度
    m_dataHistory->setMaximumHeight(90); // 增加最大高度
    m_dataHistory->setReadOnly(true);
    m_dataHistory->setFont(QFont("Consolas", 9)); // 稍微增大字体
    historyLayout->addWidget(m_dataHistory);

    rightLayout->addWidget(historyGroup, 0); // 不给历史区域拉伸因子

    // 设置控制面板和图表区域的比例
    contentLayout->addWidget(controlWidget, 1); // 控制面板获得适当空间
    contentLayout->addLayout(rightLayout, 2); // 图表区域获得更多空间但不过度挤压控制面板
    mainLayout->addLayout(contentLayout);

    // 连接信号槽
    connect(m_portComboBox, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onSerialPortChanged);
    connect(m_connectButton, &QPushButton::clicked,
            this, &MainWindow::onConnectButtonClicked);
    connect(m_transmissionButton, &QPushButton::toggled,
            this, &MainWindow::onTransmissionToggled);

    // 手动控制滑块连接
    connect(m_rpmSlider, &QSlider::valueChanged, this, &MainWindow::onManualValueChanged);
    connect(m_throttleSlider, &QSlider::valueChanged, this, &MainWindow::onManualValueChanged);
    connect(m_cylinderTempSlider, &QSlider::valueChanged, this, &MainWindow::onManualValueChanged);
    connect(m_exhaustTempSlider, &QSlider::valueChanged, this, &MainWindow::onManualValueChanged);
    connect(m_rotorTempSlider, &QSlider::valueChanged, this, &MainWindow::onManualValueChanged);
    connect(m_intakeTempSlider, &QSlider::valueChanged, this, &MainWindow::onManualValueChanged);
    connect(m_fuelPressureSlider, &QSlider::valueChanged, this, &MainWindow::onManualValueChanged);
    connect(m_intakePressureSlider, &QSlider::valueChanged, this, &MainWindow::onManualValueChanged);

    // 模式切换连接
    connect(m_manualModeRadio, &QRadioButton::toggled, this, &MainWindow::onWaveformModeChanged);
    connect(m_autoModeRadio, &QRadioButton::toggled, this, &MainWindow::onWaveformModeChanged);

    // 自动模式参数连接
    connect(m_waveformTypeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onWaveformParameterChanged);
    connect(m_frequencySpinBox, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, &MainWindow::onWaveformParameterChanged);
    connect(m_amplitudeSpinBox, QOverload<int>::of(&QSpinBox::valueChanged),
            this, &MainWindow::onWaveformParameterChanged);
    connect(m_offsetSpinBox, QOverload<int>::of(&QSpinBox::valueChanged),
            this, &MainWindow::onWaveformParameterChanged);

    // 传输间隔连接
    connect(m_intervalSpinBox, QOverload<int>::of(&QSpinBox::valueChanged),
            [this](int value) {
                if (m_dataThread) {
                    m_dataThread->setTransmissionInterval(value);
                }
            });

    // 刷新串口列表
    refreshSerialPorts();

    // 初始化手动控制显示
    updateManualControls();

    // 初始化模式切换状态
    onWaveformModeChanged();

    // 调试信息 - 验证布局修复效果
    qDebug() << "loraECU界面布局设置完成";
    qDebug() << "顶部控制区域高度范围:" << topControlWidget->minimumHeight() << "-" << topControlWidget->maximumHeight();
    qDebug() << "串口配置面板高度范围:" << serialGroup->minimumHeight() << "-" << serialGroup->maximumHeight();
    qDebug() << "控制面板宽度范围:" << controlWidget->minimumWidth() << "-" << controlWidget->maximumWidth();
    qDebug() << "串口配置面板布局修复完成，确保所有组件默认可见";
    qDebug() << "传感器参数输入范围优化完成:";
    qDebug() << "  频率范围:" << m_frequencySpinBox->minimum() << "-" << m_frequencySpinBox->maximum() << "Hz，步长:" << m_frequencySpinBox->singleStep();
    qDebug() << "  幅度范围:" << m_amplitudeSpinBox->minimum() << "-" << m_amplitudeSpinBox->maximum() << "%，步长:" << m_amplitudeSpinBox->singleStep();
    qDebug() << "  偏移范围:" << m_offsetSpinBox->minimum() << "-" << m_offsetSpinBox->maximum() << "%，步长:" << m_offsetSpinBox->singleStep();
    qDebug() << "ECU状态指示灯功能优化完成:";
    qDebug() << "  通信LED: 显示串口连接和数据接收状态（红/黄/绿表示不同通信状态）";
    qDebug() << "  飞行状态LED: 显示当前接收的飞行指令状态（常亮表示持续状态）";
    qDebug() << "  指示灯逻辑: 移除闪烁和延迟恢复机制，实现状态保持逻辑";
    qDebug() << "  与GC一致性: 两端指示灯功能和显示逻辑完全一致";
}

void MainWindow::setupSerialPort()
{
    m_serialPort = new QSerialPort(this);
    qDebug() << "串口对象创建完成";
}

void MainWindow::setupPlots()
{
    // 设置转速图表
    m_rpmPlot->addGraph();
    m_rpmPlot->graph(0)->setPen(QPen(Qt::blue));
    m_rpmPlot->xAxis->setLabel("时间 (s)");
    m_rpmPlot->yAxis->setLabel("转速 (RPM)");
    m_rpmPlot->plotLayout()->insertRow(0);
    m_rpmPlot->plotLayout()->addElement(0, 0, new QCPTextElement(m_rpmPlot, "发动机转速", QFont("sans", 10, QFont::Bold)));

    // 设置节气门图表
    m_throttlePlot->addGraph();
    m_throttlePlot->graph(0)->setPen(QPen(Qt::green));
    m_throttlePlot->xAxis->setLabel("时间 (s)");
    m_throttlePlot->yAxis->setLabel("节气门位置 (%)");
    m_throttlePlot->plotLayout()->insertRow(0);
    m_throttlePlot->plotLayout()->addElement(0, 0, new QCPTextElement(m_throttlePlot, "节气门位置", QFont("sans", 10, QFont::Bold)));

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
    m_temperaturePlot->plotLayout()->addElement(0, 0, new QCPTextElement(m_temperaturePlot, "温度读数", QFont("sans", 10, QFont::Bold)));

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
    m_pressurePlot->plotLayout()->addElement(0, 0, new QCPTextElement(m_pressurePlot, "压力读数", QFont("sans", 10, QFont::Bold)));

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

    QString transmissionLEDStyleRed =
        "QLabel {"
        "    background-color: #FF0000;"
        "    border: 2px solid #AA0000;"
        "    border-radius: 10px;"
        "    min-width: 16px;"
        "    max-width: 16px;"
        "    min-height: 16px;"
        "    max-height: 16px;"
        "}";

    // 设置接收LED初始样式
    m_takeoffLED->setStyleSheet(ledStyleInactive);
    m_landLED->setStyleSheet(ledStyleInactive);
    m_hoverLED->setStyleSheet(ledStyleInactive);
    m_returnLED->setStyleSheet(ledStyleInactive);
    m_transmissionLED->setStyleSheet(transmissionLEDStyleRed);
    m_rxBlinkLED->setStyleSheet(ledStyleInactive);

    // 设置发送LED初始样式
    m_txTakeoffLED->setStyleSheet(ledStyleInactive);
    m_txLandLED->setStyleSheet(ledStyleInactive);
    m_txHoverLED->setStyleSheet(ledStyleInactive);
    m_txReturnLED->setStyleSheet(ledStyleInactive);

    // 创建接收LED定时器
    m_takeoffLEDTimer = new QTimer(this);
    m_landLEDTimer = new QTimer(this);
    m_hoverLEDTimer = new QTimer(this);
    m_returnLEDTimer = new QTimer(this);
    m_transmissionBlinkTimer = new QTimer(this);
    m_rxBlinkTimer = new QTimer(this);

    m_takeoffLEDTimer->setSingleShot(true);
    m_landLEDTimer->setSingleShot(true);
    m_hoverLEDTimer->setSingleShot(true);
    m_returnLEDTimer->setSingleShot(true);
    m_transmissionBlinkTimer->setInterval(500); // 500ms闪烁间隔
    m_rxBlinkTimer->setSingleShot(true);

    // 创建发送LED定时器
    m_txTakeoffLEDTimer = new QTimer(this);
    m_txLandLEDTimer = new QTimer(this);
    m_txHoverLEDTimer = new QTimer(this);
    m_txReturnLEDTimer = new QTimer(this);

    m_txTakeoffLEDTimer->setSingleShot(true);
    m_txLandLEDTimer->setSingleShot(true);
    m_txHoverLEDTimer->setSingleShot(true);
    m_txReturnLEDTimer->setSingleShot(true);

    // 连接接收LED定时器信号
    connect(m_takeoffLEDTimer, &QTimer::timeout, this, &MainWindow::onTakeoffLEDTimeout);
    connect(m_landLEDTimer, &QTimer::timeout, this, &MainWindow::onLandLEDTimeout);
    connect(m_hoverLEDTimer, &QTimer::timeout, this, &MainWindow::onHoverLEDTimeout);
    connect(m_returnLEDTimer, &QTimer::timeout, this, &MainWindow::onReturnLEDTimeout);
    connect(m_rxBlinkTimer, &QTimer::timeout, this, &MainWindow::onRxBlink);

    // 连接发送LED定时器信号
    connect(m_txTakeoffLEDTimer, &QTimer::timeout, this, &MainWindow::onTxTakeoffLEDTimeout);
    connect(m_txLandLEDTimer, &QTimer::timeout, this, &MainWindow::onTxLandLEDTimeout);
    connect(m_txHoverLEDTimer, &QTimer::timeout, this, &MainWindow::onTxHoverLEDTimeout);
    connect(m_txReturnLEDTimer, &QTimer::timeout, this, &MainWindow::onTxReturnLEDTimeout);

    qDebug() << "ECU状态指示灯初始化完成";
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

        // 设置串口参数
        m_serialPort->setBaudRate(m_baudRateComboBox->currentText().toInt());

        QSerialPort::DataBits dataBits = static_cast<QSerialPort::DataBits>(m_dataBitsComboBox->currentText().toInt());
        m_serialPort->setDataBits(dataBits);

        QSerialPort::Parity parity = QSerialPort::NoParity;
        if (m_parityComboBox->currentText() == "奇校验") {
            parity = QSerialPort::OddParity;
        } else if (m_parityComboBox->currentText() == "偶校验") {
            parity = QSerialPort::EvenParity;
        }
        m_serialPort->setParity(parity);

        QSerialPort::StopBits stopBits = (m_stopBitsComboBox->currentText() == "2") ?
                                        QSerialPort::TwoStop : QSerialPort::OneStop;
        m_serialPort->setStopBits(stopBits);

        m_serialPort->setFlowControl(QSerialPort::NoFlowControl);

        if (m_serialPort->open(QIODevice::ReadWrite)) {
            m_connectButton->setText("断开");
            m_connectionStatus->setText("已连接");
            m_connectionStatus->setStyleSheet("color: green;");

            // 设置数据传输线程的串口
            m_dataThread->setSerialPort(m_serialPort);

            qDebug() << "ECU模拟器：串口连接成功:" << portName;
            addToHistory(QString("串口连接成功: %1").arg(portName));
        } else {
            qDebug() << "ECU模拟器：串口连接失败:" << m_serialPort->errorString();
            addToHistory(QString("串口连接失败: %1").arg(m_serialPort->errorString()));
        }
    } else {
        // 断开串口连接
        qDebug() << "ECU模拟器：开始断开串口连接流程...";

        // 1. 首先停止数据传输，避免线程访问已关闭的串口
        if (m_isTransmitting) {
            qDebug() << "ECU模拟器：断开连接：停止数据传输...";
            m_transmissionButton->setChecked(false);
            onTransmissionToggled();
        }

        // 2. 等待所有线程完全停止
        if (m_dataThread) {
            qDebug() << "ECU模拟器：断开连接：等待数据传输线程停止...";
            m_dataThread->stopTransmission();
            if (!m_dataThread->wait(3000)) {
                qDebug() << "警告：ECU数据传输线程未能在3秒内停止";
                m_dataThread->terminate();
                m_dataThread->wait(1000);
            }
        }

        if (m_receiveThread) {
            qDebug() << "ECU模拟器：断开连接：等待数据接收线程停止...";
            m_receiveThread->stopReceiving();
            if (!m_receiveThread->wait(3000)) {
                qDebug() << "警告：ECU数据接收线程未能在3秒内停止";
                m_receiveThread->terminate();
                m_receiveThread->wait(1000);
            }
        }

        // 3. 关闭串口
        if (m_serialPort->isOpen()) {
            m_serialPort->close();
            qDebug() << "ECU模拟器：串口已关闭";
        }

        // 4. 更新UI状态
        m_connectButton->setText("连接");
        m_connectionStatus->setText("未连接");
        m_connectionStatus->setStyleSheet("color: red;");

        // 5. 更新通信状态指示灯
        updateCommStatusLED(false, false);

        qDebug() << "ECU模拟器：串口已安全断开，所有线程已停止";
        addToHistory("串口已安全断开");
    }
}

void MainWindow::onTransmissionToggled()
{
    // 使用状态互斥锁保护传输状态变更操作
    QMutexLocker stateLock(&m_stateMutex);

    qDebug() << "=== ECU传输状态切换开始 ===";
    qDebug() << "当前线程ID:" << QThread::currentThreadId();
    qDebug() << "按钮状态:" << (m_transmissionButton->isChecked() ? "选中" : "未选中");
    qDebug() << "当前传输状态:" << (m_isTransmitting ? "进行中" : "已停止");

    if (m_transmissionButton->isChecked()) {
        // 开始数据传输
        qDebug() << "开始ECU数据传输流程...";

        if (!m_serialPort || !m_serialPort->isOpen()) {
            qDebug() << "错误：串口未连接，无法开始数据传输";
            m_transmissionButton->setChecked(false);
            addToHistory("错误: 请先连接串口");
            return;
        }

        // 线程安全地更新传输状态
        m_isTransmitting = true;
        qDebug() << "状态已更新：m_isTransmitting = true";

        // UI更新保护
        {
            QMutexLocker uiLock(&m_uiUpdateMutex);
            m_transmissionButton->setText("停止传输");
            qDebug() << "UI已更新：按钮文本改为'停止传输'";
        }

        // 清除所有图表数据，重新开始
        qDebug() << "清除图表数据并重置时间基准...";
        clearAllPlots();

        // 重置波形时间并启动数据更新定时器
        m_waveformTime = 0.0;
        m_dataUpdateTimer->start();
        qDebug() << "ECU模拟器：波形时间已重置为0，数据更新定时器已启动";

        // 设置传输间隔
        int interval = m_intervalSpinBox->value();
        qDebug() << "设置传输间隔:" << interval << "ms";
        m_dataThread->setTransmissionInterval(interval);

        // 设置串口给两个线程
        qDebug() << "设置串口给传输和接收线程...";
        m_dataThread->setSerialPort(m_serialPort);
        m_receiveThread->setSerialPort(m_serialPort);

        // 启动数据传输线程（ECU→GS数据发送）
        qDebug() << "启动数据传输线程...";
        m_dataThread->startTransmission();

        // 启动数据接收线程（GS→ECU指令接收）
        qDebug() << "启动数据接收线程...";
        m_receiveThread->startReceiving();

        // 更新通信状态指示灯（串口已连接但尚未接收到数据）
        qDebug() << "更新通信状态指示灯...";
        updateCommStatusLED(true, false);

        qDebug() << "ECU数据传输已开始 - 主线程ID:" << QThread::currentThreadId();
        addToHistory(QString("[%1] 数据传输已开始").arg(QDateTime::currentDateTime().toString("hh:mm:ss")));

    } else {
        // 停止数据传输
        qDebug() << "停止ECU数据传输流程...";

        // 线程安全地更新传输状态
        m_isTransmitting = false;
        qDebug() << "状态已更新：m_isTransmitting = false";

        // UI更新保护
        {
            QMutexLocker uiLock(&m_uiUpdateMutex);
            m_transmissionButton->setText("开始传输");
            qDebug() << "UI已更新：按钮文本改为'开始传输'";
        }

        // 停止数据更新定时器
        m_dataUpdateTimer->stop();
        qDebug() << "ECU模拟器：数据更新定时器已停止";

        // 停止数据传输线程（ECU→GS数据发送）
        qDebug() << "停止数据传输线程...";
        m_dataThread->stopTransmission();

        // 停止数据接收线程（GS→ECU指令接收）
        qDebug() << "停止数据接收线程...";
        m_receiveThread->stopReceiving();

        // 更新通信状态指示灯（串口未连接）
        qDebug() << "更新通信状态指示灯...";
        updateCommStatusLED(false, false);

        qDebug() << "ECU数据传输已停止";
        addToHistory(QString("[%1] 数据传输已停止").arg(QDateTime::currentDateTime().toString("hh:mm:ss")));
    }

    qDebug() << "=== ECU传输状态切换完成 ===";
}

void MainWindow::onManualValueChanged()
{
    // 更新手动控制显示
    updateManualControls();

    // 如果是手动模式，更新传感器数据
    if (m_manualModeRadio->isChecked()) {
        m_currentData.engineRPM = m_rpmSlider->value();
        m_currentData.throttlePos = m_throttleSlider->value();
        m_currentData.cylinderTemp = m_cylinderTempSlider->value();
        m_currentData.exhaustTemp = m_exhaustTempSlider->value();
        m_currentData.rotorTemp = m_rotorTempSlider->value();
        m_currentData.intakeTemp = m_intakeTempSlider->value();
        m_currentData.fuelPressure = m_fuelPressureSlider->value();
        m_currentData.intakePressure = m_intakePressureSlider->value();

        // 更新传输线程的数据
        if (m_dataThread) {
            m_dataThread->setSensorData(m_currentData);
        }
    }
}

void MainWindow::onWaveformModeChanged()
{
    bool isAutoMode = m_autoModeRadio->isChecked();

    // 启用/禁用相应的控件
    m_waveformTypeCombo->setEnabled(isAutoMode);
    m_frequencySpinBox->setEnabled(isAutoMode);
    m_amplitudeSpinBox->setEnabled(isAutoMode);
    m_offsetSpinBox->setEnabled(isAutoMode);

    m_rpmSlider->setEnabled(!isAutoMode);
    m_throttleSlider->setEnabled(!isAutoMode);
    m_cylinderTempSlider->setEnabled(!isAutoMode);
    m_exhaustTempSlider->setEnabled(!isAutoMode);
    m_rotorTempSlider->setEnabled(!isAutoMode);
    m_intakeTempSlider->setEnabled(!isAutoMode);
    m_fuelPressureSlider->setEnabled(!isAutoMode);
    m_intakePressureSlider->setEnabled(!isAutoMode);

    qDebug() << "操作模式切换:" << (isAutoMode ? "自动模式" : "手动模式");
}

void MainWindow::onWaveformParameterChanged()
{
    // 更新波形参数
    m_waveformType = (m_waveformTypeCombo->currentIndex() == 0) ? WAVE_SINE : WAVE_TRIANGLE;
    m_waveformFrequency = m_frequencySpinBox->value();
    m_waveformAmplitude = m_amplitudeSpinBox->value();
    m_waveformOffset = m_offsetSpinBox->value();

    qDebug() << "波形参数更新: 类型=" << m_waveformType
             << "频率=" << m_waveformFrequency
             << "幅度=" << m_waveformAmplitude
             << "偏移=" << m_waveformOffset;
}

// 处理接收到的飞行指令（使用新的指令编码）
void MainWindow::onCommandReceived(FlightCommand cmd)
{
    QString cmdName;
    switch (cmd) {
        case CMD_START:         // 0x04 - 启动
            cmdName = "启动";
            break;
        case CMD_STOP:          // 0x00 - 停机
            cmdName = "停机";
            break;
        case CMD_IDLE:          // 0x05 - 怠速
            cmdName = "怠速";
            break;
        case CMD_FLIGHT:        // 0x08 - 飞行油门控制
            cmdName = "飞行";
            break;
        default:
            cmdName = "未知";
            break;
    }

    // 更新当前传感器数据中的飞行指令状态
    m_currentData.currentCommand = cmd;

    m_flightStatus->setText(QString("状态: 接收到%1指令").arg(cmdName));
    addToHistory(QString("[%1] 接收到%2指令").arg(QDateTime::currentDateTime().toString("hh:mm:ss")).arg(cmdName));

    // 激活对应的接收状态指示灯
    activateFlightLED(cmd);

    // 接收闪烁指示
    blinkRxLED();

    // 更新接收指令记录
    updateCommandRecord(cmd, true);

    // 更新通信状态指示灯（串口已连接且正在接收数据）
    updateCommStatusLED(true, true);

    qDebug() << "ECU模拟器：接收到飞行指令:" << cmdName << "(0x" << QString::number(static_cast<int>(cmd), 16).toUpper() << ")";
}
void MainWindow::onRawDataTransmitted(const QByteArray &data)
{
    // 显示原始传输数据（十六进制格式）
    QString hexData = data.toHex(' ').toUpper();
    qDebug() << "传输原始数据:" << hexData;

    // 每10个原始数据帧显示一次，避免界面过于拥挤
    static int rawUpdateCounter = 0;
    if (++rawUpdateCounter >= 10) {
        rawUpdateCounter = 0;
        addToHistory(QString("[%1] 传输数据: %2").arg(QDateTime::currentDateTime().toString("hh:mm:ss")).arg(hexData));
    }
}

void MainWindow::updateSensorData()
{
    if (m_autoModeRadio->isChecked()) {
        // 自动模式：生成波形数据
        generateWaveformData();

        // 更新传输线程的数据
        if (m_dataThread) {
            m_dataThread->setSensorData(m_currentData);
        }
    }

    // 使用互斥锁保护数据缓冲区的线程安全访问
    {
        QMutexLocker locker(&m_dataBufferMutex);

        // 添加数据到绘图缓冲区 - 使用波形时间作为时间基准
        double currentTime = m_waveformTime;

        m_timeData.append(currentTime);
        m_rpmData.append(m_currentData.engineRPM);
        m_throttleData.append(m_currentData.throttlePos);
        m_cylinderTempData.append(m_currentData.cylinderTemp / 10.0);
        m_exhaustTempData.append(m_currentData.exhaustTemp / 10.0);
        m_rotorTempData.append(m_currentData.rotorTemp / 10.0);
        m_intakeTempData.append(m_currentData.intakeTemp / 10.0);
        m_fuelPressureData.append(m_currentData.fuelPressure / 10.0);
        m_intakePressureData.append(m_currentData.intakePressure / 10.0);

        // 限制数据缓冲区大小（保留最近500个数据点）
        const int maxDataPoints = 500;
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

    double timeRange = 30.0; // 显示最近30秒
    double currentTime = timeDataCopy.last();

    // 更新转速图表
    m_rpmPlot->graph(0)->setData(timeDataCopy, rpmDataCopy);
    m_rpmPlot->xAxis->setRange(currentTime - timeRange, currentTime);
    m_rpmPlot->yAxis->rescale();
    m_rpmPlot->replot();

    // 更新节气门图表
    m_throttlePlot->graph(0)->setData(timeDataCopy, throttleDataCopy);
    m_throttlePlot->xAxis->setRange(currentTime - timeRange, currentTime);
    m_throttlePlot->yAxis->rescale();
    m_throttlePlot->replot();

    // 更新温度图表
    m_temperaturePlot->graph(0)->setData(timeDataCopy, cylinderTempDataCopy);
    m_temperaturePlot->graph(1)->setData(timeDataCopy, exhaustTempDataCopy);
    m_temperaturePlot->graph(2)->setData(timeDataCopy, rotorTempDataCopy);
    m_temperaturePlot->graph(3)->setData(timeDataCopy, intakeTempDataCopy);
    m_temperaturePlot->xAxis->setRange(currentTime - timeRange, currentTime);
    m_temperaturePlot->yAxis->rescale();
    m_temperaturePlot->replot();

    // 更新压力图表
    m_pressurePlot->graph(0)->setData(timeDataCopy, fuelPressureDataCopy);
    m_pressurePlot->graph(1)->setData(timeDataCopy, intakePressureDataCopy);
    m_pressurePlot->xAxis->setRange(currentTime - timeRange, currentTime);
    m_pressurePlot->yAxis->rescale();
    m_pressurePlot->replot();
}

void MainWindow::updateManualControls()
{
    // 更新标签显示当前值
    m_rpmLabel->setText(QString("%1 RPM").arg(m_rpmSlider->value()));
    m_throttleLabel->setText(QString("%1 %").arg(m_throttleSlider->value()));
    m_cylinderTempLabel->setText(QString("%1 °C").arg(m_cylinderTempSlider->value() / 10.0, 0, 'f', 1));
    m_exhaustTempLabel->setText(QString("%1 °C").arg(m_exhaustTempSlider->value() / 10.0, 0, 'f', 1));
    m_rotorTempLabel->setText(QString("%1 °C").arg(m_rotorTempSlider->value() / 10.0, 0, 'f', 1));
    m_intakeTempLabel->setText(QString("%1 °C").arg(m_intakeTempSlider->value() / 10.0, 0, 'f', 1));
    m_fuelPressureLabel->setText(QString("%1 kPa").arg(m_fuelPressureSlider->value() / 10.0, 0, 'f', 1));
    m_intakePressureLabel->setText(QString("%1 kPa").arg(m_intakePressureSlider->value() / 10.0, 0, 'f', 1));
}

void MainWindow::generateWaveformData()
{
    // 更新波形时间
    m_waveformTime += 0.1; // 100ms增量

    // 生成基础波形值（0-1范围）
    double baseValue = generateWaveformValue(m_waveformTime, m_waveformFrequency, 1, 0, m_waveformType);

    // 应用幅度和偏移，转换为百分比
    double percentage = (baseValue * m_waveformAmplitude / 100.0) + (m_waveformOffset / 100.0);
    percentage = qBound(0.0, percentage, 1.0); // 限制在0-1范围内

    // 根据百分比计算各传感器的值
    m_currentData.engineRPM = static_cast<quint16>(percentage * 8000); // 0-8000 RPM
    m_currentData.throttlePos = static_cast<quint16>(percentage * 100); // 0-100%

    // 温度值（考虑合理的温度范围）
    m_currentData.cylinderTemp = static_cast<quint16>(200 + percentage * 1300); // 20-150°C
    m_currentData.exhaustTemp = static_cast<quint16>(300 + percentage * 1700); // 30-200°C
    m_currentData.rotorTemp = static_cast<quint16>(200 + percentage * 1000); // 20-120°C
    m_currentData.intakeTemp = static_cast<quint16>(100 + percentage * 700); // 10-80°C

    // 压力值
    m_currentData.fuelPressure = static_cast<quint16>(100 + percentage * 700); // 10-80kPa
    m_currentData.intakePressure = static_cast<quint16>(800 + percentage * 400); // 80-120kPa
}

double MainWindow::generateWaveformValue(double time, double frequency, int amplitude, int offset, WaveformType type)
{
    double value = 0.0;
    double phase = 2.0 * M_PI * frequency * time;

    switch (type) {
        case WAVE_SINE:
            value = sin(phase);
            break;
        case WAVE_TRIANGLE:
            // 三角波生成
            value = 2.0 * asin(sin(phase)) / M_PI;
            break;
    }

    // 归一化到0-1范围
    value = (value + 1.0) / 2.0;

    // 应用幅度和偏移
    value = (value * amplitude / 100.0) + (offset / 100.0);

    return qBound(0.0, value, 1.0);
}

void MainWindow::addToHistory(const QString &message)
{
    // 添加消息到历史显示
    m_dataHistory->append(message);

    // 限制历史记录行数，避免内存占用过多
    QTextDocument *doc = m_dataHistory->document();
    if (doc->blockCount() > 500) {
        QTextCursor cursor = m_dataHistory->textCursor();
        cursor.movePosition(QTextCursor::Start);
        cursor.movePosition(QTextCursor::Down, QTextCursor::KeepAnchor, 50);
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
            qDebug() << "ECU模拟器：启动指示灯激活并保持常亮状态";
            break;
        case CMD_STOP:          // 0x00 - 停机
            setLEDStatus(m_landLED, true);
            qDebug() << "ECU模拟器：停机指示灯激活并保持常亮状态";
            break;
        case CMD_IDLE:          // 0x05 - 怠速
            setLEDStatus(m_hoverLED, true);
            qDebug() << "ECU模拟器：怠速指示灯激活并保持常亮状态";
            break;
        case CMD_FLIGHT:        // 0x08 - 飞行油门控制
            setLEDStatus(m_returnLED, true);
            qDebug() << "ECU模拟器：飞行指示灯激活并保持常亮状态";
            break;
        default:
            qDebug() << "ECU模拟器：未知飞行指令，所有状态指示灯关闭";
            break;
    }

    qDebug() << "ECU模拟器：飞行状态切换完成，当前状态:" << QString::number(static_cast<int>(cmd), 16).toUpper();
}

// 激活已发送的飞行指令LED（新增）
void MainWindow::activateSentFlightLED(FlightCommand cmd)
{
    // 首先关闭所有发送飞行状态指示灯
    setLEDStatus(m_txTakeoffLED, false);
    setLEDStatus(m_txLandLED, false);
    setLEDStatus(m_txHoverLED, false);
    setLEDStatus(m_txReturnLED, false);

    // 停止所有发送飞行状态LED定时器
    m_txTakeoffLEDTimer->stop();
    m_txLandLEDTimer->stop();
    m_txHoverLEDTimer->stop();
    m_txReturnLEDTimer->stop();

    // 根据发送的指令激活对应的状态指示灯（持续点亮）
    QString cmdName;
    switch (cmd) {
        case CMD_START:         // 0x04 - 启动
            setLEDStatus(m_txTakeoffLED, true);
            cmdName = "启动";
            qDebug() << "ECU模拟器：发送启动指示灯激活并保持常亮状态";
            break;
        case CMD_STOP:          // 0x00 - 停机
            setLEDStatus(m_txLandLED, true);
            cmdName = "停机";
            qDebug() << "ECU模拟器：发送停机指示灯激活并保持常亮状态";
            break;
        case CMD_IDLE:          // 0x05 - 怠速
            setLEDStatus(m_txHoverLED, true);
            cmdName = "怠速";
            qDebug() << "ECU模拟器：发送怠速指示灯激活并保持常亮状态";
            break;
        case CMD_FLIGHT:        // 0x08 - 飞行油门控制
            setLEDStatus(m_txReturnLED, true);
            cmdName = "飞行";
            qDebug() << "ECU模拟器：发送飞行指示灯激活并保持常亮状态";
            break;
        default:
            cmdName = "未知";
            qDebug() << "ECU模拟器：发送未知飞行指令，所有发送状态指示灯关闭";
            break;
    }

    qDebug() << "ECU模拟器：发送飞行状态切换完成，发送状态:" << QString::number(static_cast<int>(cmd), 16).toUpper();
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

    // 停止传输闪烁定时器（移除闪烁功能）
    m_transmissionBlinkTimer->stop();

    if (connected && receiving) {
        m_transmissionLED->setStyleSheet(commLEDStyleGreen);
        qDebug() << "ECU通信状态LED：绿色（串口已连接且正在接收数据）";
    } else if (connected) {
        m_transmissionLED->setStyleSheet(commLEDStyleYellow);
        qDebug() << "ECU通信状态LED：黄色（串口已连接但未接收到数据）";
    } else {
        m_transmissionLED->setStyleSheet(commLEDStyleRed);
        qDebug() << "ECU通信状态LED：红色（串口未连接或通信异常）";
    }
}

// LED定时器槽函数（已废弃：改为状态保持逻辑，不再自动恢复）
void MainWindow::onTakeoffLEDTimeout()
{
    // 不再自动关闭指示灯，状态由新指令切换时控制
    qDebug() << "ECU模拟器：启动指示灯定时器触发（已废弃，状态保持模式）";
}

void MainWindow::onLandLEDTimeout()
{
    // 不再自动关闭指示灯，状态由新指令切换时控制
    qDebug() << "ECU模拟器：停机指示灯定时器触发（已废弃，状态保持模式）";
}

void MainWindow::onHoverLEDTimeout()
{
    // 不再自动关闭指示灯，状态由新指令切换时控制
    qDebug() << "ECU模拟器：怠速指示灯定时器触发（已废弃，状态保持模式）";
}

void MainWindow::onReturnLEDTimeout()
{
    // 不再自动关闭指示灯，状态由新指令切换时控制
    qDebug() << "ECU模拟器：飞行指示灯定时器触发（已废弃，状态保持模式）";
}

// 新增发送LED定时器槽函数
void MainWindow::onTxTakeoffLEDTimeout()
{
    qDebug() << "ECU模拟器：发送启动指示灯定时器触发（状态保持模式）";
}

void MainWindow::onTxLandLEDTimeout()
{
    qDebug() << "ECU模拟器：发送停机指示灯定时器触发（状态保持模式）";
}

void MainWindow::onTxHoverLEDTimeout()
{
    qDebug() << "ECU模拟器：发送怠速指示灯定时器触发（状态保持模式）";
}

void MainWindow::onTxReturnLEDTimeout()
{
    qDebug() << "ECU模拟器：发送飞行指示灯定时器触发（状态保持模式）";
}

void MainWindow::onRxBlink()
{
    // 接收闪烁结束，熄灭LED
    setLEDStatus(m_rxBlinkLED, false);
    qDebug() << "ECU模拟器：接收闪烁结束";
}

// 接收闪烁指示（新增）
void MainWindow::blinkRxLED()
{
    // 闪烁一次：点亮200ms后熄灭
    setLEDStatus(m_rxBlinkLED, true);
    m_rxBlinkTimer->start(200);
}

// 更新指令记录（新增）
void MainWindow::updateCommandRecord(FlightCommand cmd, bool isReceived)
{
    QString cmdName;
    switch (cmd) {
        case CMD_START:  cmdName = "启动"; break;
        case CMD_STOP:   cmdName = "停机"; break;
        case CMD_IDLE:   cmdName = "怠速"; break;
        case CMD_FLIGHT: cmdName = "飞行"; break;
        default:         cmdName = "未知"; break;
    }

    QString timeStr = QDateTime::currentDateTime().toString("hh:mm:ss");

    if (isReceived) {
        m_lastReceivedCommandLabel->setText(QString("最后接收: %1 (%2)")
                                           .arg(cmdName)
                                           .arg(timeStr));
    } else {
        m_lastSentCommandLabel->setText(QString("最后发送: %1 (%2)")
                                       .arg(cmdName)
                                       .arg(timeStr));
    }
}

// 清除所有图表数据的函数 - 增强版本，防止重新开始时的卡顿
void MainWindow::clearAllPlots()
{
    qDebug() << "ECU模拟器：开始清除所有图表数据并重置时间基准...";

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

    // 重置时间基准 - 确保新的数据传输从0开始
    m_waveformTime = 0.0;
    qDebug() << "ECU模拟器：波形时间已重置为0";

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
        m_rpmPlot->xAxis->setRange(0, 30);
        m_rpmPlot->yAxis->setRange(0, 8000);
    }
    if (m_throttlePlot) {
        m_throttlePlot->xAxis->setRange(0, 30);
        m_throttlePlot->yAxis->setRange(0, 100);
    }
    if (m_temperaturePlot) {
        m_temperaturePlot->xAxis->setRange(0, 30);
        m_temperaturePlot->yAxis->setRange(0, 200);
    }
    if (m_pressurePlot) {
        m_pressurePlot->xAxis->setRange(0, 30);
        m_pressurePlot->yAxis->setRange(0, 120);
    }

    // 使用异步重绘避免UI卡顿
    QTimer::singleShot(0, [this]() {
        if (m_rpmPlot) m_rpmPlot->replot(QCustomPlot::rpQueuedReplot);
        if (m_throttlePlot) m_throttlePlot->replot(QCustomPlot::rpQueuedReplot);
        if (m_temperaturePlot) m_temperaturePlot->replot(QCustomPlot::rpQueuedReplot);
        if (m_pressurePlot) m_pressurePlot->replot(QCustomPlot::rpQueuedReplot);
        qDebug() << "ECU模拟器：所有图表异步重绘完成";
    });

    qDebug() << "ECU模拟器：所有图表数据已清除，时间基准已重置";
}

// 线程健康监控函数
void MainWindow::monitorThreadHealth()
{
    QStringList threadStatus;

    // 检查数据传输线程状态
    if (m_dataThread) {
        QString status = QString("数据传输线程: %1").arg(m_dataThread->isRunning() ? "运行中" : "已停止");
        threadStatus << status;

        if (m_isTransmitting && !m_dataThread->isRunning()) {
            qDebug() << "警告：数据传输应该运行但线程已停止";
            addToHistory("警告：数据传输线程异常停止");
        }
    }

    // 检查数据接收线程状态
    if (m_receiveThread) {
        QString status = QString("数据接收线程: %1").arg(m_receiveThread->isRunning() ? "运行中" : "已停止");
        threadStatus << status;

        if (m_isTransmitting && !m_receiveThread->isRunning()) {
            qDebug() << "警告：数据接收应该运行但线程已停止";
            addToHistory("警告：数据接收线程异常停止");
        }
    }

    // 检查内存使用情况
    {
        QMutexLocker locker(&m_dataBufferMutex);
        int totalDataPoints = m_timeData.size();
        if (totalDataPoints > 800) { // 超过正常限制
            qDebug() << "警告：ECU数据缓冲区过大，当前数据点数:" << totalDataPoints;
        }
    }

    // 每分钟输出一次详细状态
    static int monitorCount = 0;
    if (++monitorCount >= 12) { // 5秒 * 12 = 60秒
        monitorCount = 0;
        qDebug() << "ECU线程健康监控报告:" << threadStatus.join(", ");
        qDebug() << "ECU主线程ID:" << QThread::currentThreadId();

        // 输出接收性能统计
        if (m_receiveThread) {
            qDebug() << "ECU接收性能统计 - 总接收字节数:" << m_receiveThread->getTotalBytesReceived()
                     << "，总接收帧数:" << m_receiveThread->getTotalFramesReceived()
                     << "，总错误帧数:" << m_receiveThread->getTotalFrameErrors();
        }
    }
}

// 包含MOC生成的代码
#include "mainwindow.moc"
