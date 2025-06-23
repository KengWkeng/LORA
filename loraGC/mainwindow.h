#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QComboBox>
#include <QPushButton>
#include <QLabel>
#include <QTextEdit>
#include <QTimer>
#include <QThread>
#include <QMutex>
#include <QMutexLocker>
#include <QAtomicInt>
#include <QQueue>
#include <QWaitCondition>
#include <QDateTime>
#include <QDir>
#include <QTextStream>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QDebug>
#include <QElapsedTimer>
#include "qcustomplot.h"

// 串口访问管理器 - 确保线程安全的串口读写操作
class SerialPortManager {
public:
    static SerialPortManager& instance() {
        static SerialPortManager instance;
        return instance;
    }

    void setSerialPort(QSerialPort *port) {
        QMutexLocker locker(&m_mutex);
        m_serialPort = port;
        qDebug() << "串口管理器：设置串口对象" << (port ? "成功" : "为空") << " - 线程ID:" << QThread::currentThreadId();
    }

    // 线程安全的串口读取操作 - 增强调试版本
    QByteArray readData() {
        QMutexLocker locker(&m_mutex);
        if (m_serialPort && m_serialPort->isOpen()) {
            QByteArray data = m_serialPort->readAll();
            if (!data.isEmpty()) {
                // 详细的读取调试信息
                static int readCount = 0;
                static int totalBytesRead = 0;
                readCount++;
                totalBytesRead += data.size();

                // 每100次读取输出一次统计信息
                if (readCount % 100 == 0) {
                    qDebug() << "=== 串口管理器读取统计 ===";
                    qDebug() << "读取次数:" << readCount;
                    qDebug() << "累计字节数:" << totalBytesRead;
                    qDebug() << "平均每次读取:" << (totalBytesRead / readCount) << "字节";
                    qDebug() << "当前线程ID:" << QThread::currentThreadId();
                    qDebug() << "当前数据包大小:" << data.size() << "字节";
                    qDebug() << "十六进制数据:" << data.toHex(' ').toUpper();
                    qDebug() << "========================";
                }
            }
            return data;
        }
        return QByteArray();
    }

    // 线程安全的串口写入操作 - 增强调试版本
    qint64 writeData(const QByteArray &data) {
        QMutexLocker locker(&m_mutex);
        if (m_serialPort && m_serialPort->isOpen()) {
            qint64 bytesWritten = m_serialPort->write(data);

            // 详细的写入调试信息
            static int writeCount = 0;
            static int totalBytesWritten = 0;
            writeCount++;
            totalBytesWritten += bytesWritten;

            // 每50次写入输出一次统计信息
            if (writeCount % 50 == 0) {
                qDebug() << "=== 串口管理器写入统计 ===";
                qDebug() << "写入次数:" << writeCount;
                qDebug() << "累计字节数:" << totalBytesWritten;
                qDebug() << "平均每次写入:" << (totalBytesWritten / writeCount) << "字节";
                qDebug() << "当前线程ID:" << QThread::currentThreadId();
                qDebug() << "当前写入:" << bytesWritten << "/" << data.size() << "字节";
                qDebug() << "十六进制数据:" << data.toHex(' ').toUpper();
                qDebug() << "========================";
            }

            return bytesWritten;
        }
        return -1;
    }

    // 线程安全的数据可用性检查
    bool hasDataAvailable() {
        QMutexLocker locker(&m_mutex);
        if (m_serialPort && m_serialPort->isOpen()) {
            return m_serialPort->bytesAvailable() > 0;
        }
        return false;
    }

    // 线程安全的非阻塞等待数据（优化版本，减少阻塞时间）
    bool waitForData(int timeoutMs) {
        QMutexLocker locker(&m_mutex);
        if (m_serialPort && m_serialPort->isOpen()) {
            return m_serialPort->waitForReadyRead(timeoutMs);
        }
        return false;
    }

    // 检查串口连接状态
    bool isConnected() {
        QMutexLocker locker(&m_mutex);
        return m_serialPort && m_serialPort->isOpen();
    }

    // 获取可用字节数
    qint64 bytesAvailable() {
        QMutexLocker locker(&m_mutex);
        if (m_serialPort && m_serialPort->isOpen()) {
            return m_serialPort->bytesAvailable();
        }
        return 0;
    }

private:
    SerialPortManager() : m_serialPort(nullptr) {}
    QSerialPort *m_serialPort;
    QMutex m_mutex; // 全局串口访问互斥锁
};

// 通信协议定义 - 符合实际RS232协议规范
#pragma pack(push, 1)

// 飞行指令类型 - 根据实际协议规范定义
enum FlightCommand : quint8 {
    CMD_STOP = 0x00,        // 0000-停机
    CMD_START = 0x04,       // 0100-启动
    CMD_IDLE = 0x05,        // 0101-怠速
    CMD_FLIGHT = 0x08       // 1000-飞行油门控制
};

// ECU→地面站数据帧结构 (17字节)
struct ECUToGSFrame {
    quint8 sync1;           // [0] 同步字节1: 0x7F
    quint8 sync2;           // [1] 同步字节2: 0x7F
    quint8 rpmLow;          // [2] 转速低8位
    quint8 rpmHigh;         // [3] 转速高8位
    quint8 throttleLow;     // [4] 节气门开度低8位
    quint8 throttleHigh;    // [5] 节气门开度高8位
    quint8 cylinderTemp;    // [6] 缸温（实际温度-40）
    quint8 exhaustTemp;     // [7] 排温（实际温度×5）
    quint8 fuelPressureLow; // [8] 燃油压力低8位
    quint8 fuelPressureHigh;// [9] 燃油压力高8位
    quint8 rotorTemp;       // [10] 转子温度（实际温度-40）
    quint8 intakeTemp;      // [11] 进气温度（实际温度-40）
    quint8 intakePressure;  // [12] 进气压力
    quint8 flightCommand;   // [13] 飞行指令状态
    quint8 checksum;        // [14] 校验位（0~12数据之和的低8位）
    quint8 endMarker1;      // [15] 结束标记: 0x0D
    quint8 endMarker2;      // [16] 结束标记: 0x0A
};

// 地面站→ECU指令帧结构 (6字节)
struct GSToECUFrame {
    quint8 sync1;           // [0] 同步字节1: 0x9F
    quint8 sync2;           // [1] 同步字节2: 0x9F
    quint8 flightCommand;   // [2] 飞行指令
    quint8 checksum;        // [3] 校验位（0~2数据之和的低8位）
    quint8 endMarker1;      // [4] 结束标记: 0x0D
    quint8 endMarker2;      // [5] 结束标记: 0x0A
};

// 传感器数据结构 - 用于内部数据处理和显示
struct SensorData {
    quint16 engineRPM;      // 发动机转速 (RPM)
    quint16 throttlePos;    // 节气门位置 (0-100%)
    qint16 cylinderTemp;    // 缸温 (°C)
    qint16 exhaustTemp;     // 排温 (°C)
    qint16 rotorTemp;       // 转子温度 (°C)
    qint16 intakeTemp;      // 进气温度 (°C)
    quint16 fuelPressure;   // 燃油压力 (kPa)
    quint16 intakePressure; // 进气压力 (kPa)
    FlightCommand currentCommand; // 当前飞行指令
    quint64 timestamp;      // 时间戳
};

#pragma pack(pop)

// 传输记录结构 - 用于记录飞行指令发送
struct TransmissionRecord {
    quint64 timestamp;          // 时间戳
    FlightCommand command;      // 发送的飞行指令
    QString commandName;        // 指令名称
    QString systemTime;         // 系统时间字符串
};

// 数据存储线程类 - 专门处理文件I/O操作
class DataStorageThread : public QThread {
    Q_OBJECT

public:
    explicit DataStorageThread(QObject *parent = nullptr);
    ~DataStorageThread();

    void startRecording(const QString &fileName);
    void stopRecording();
    void addDataToQueue(const SensorData &data);
    void addTransmissionRecord(FlightCommand cmd); // 新增：添加传输记录

protected:
    void run() override;

signals:
    void recordingStarted(const QString &fileName);
    void recordingStopped();
    void recordingError(const QString &error);

private:
    QMutex m_mutex;
    QWaitCondition m_condition;
    bool m_running;
    bool m_recording;
    QString m_fileName;
    QQueue<SensorData> m_dataQueue;
    QQueue<TransmissionRecord> m_transmissionQueue; // 新增：传输记录队列
    QTextStream *m_csvStream;
    QFile *m_csvFile;

    // 自动保存机制
    QElapsedTimer m_autoSaveTimer; // 自动保存定时器
    int m_autoSaveInterval; // 自动保存间隔（毫秒）
    int m_pendingWrites; // 待写入记录数

    void processDataQueue();
    void processTransmissionQueue(); // 新增：处理传输记录队列
    void writeDataToCSV(const SensorData &data);
    void writeTransmissionToCSV(const TransmissionRecord &record); // 新增：写入传输记录
    void openCSVFile();
    void closeCSVFile();
    void autoSaveCheck(); // 新增：自动保存检查
};

// 数据采集线程类 - 专门处理ECU→GS数据接收
class DataCollectionThread : public QThread {
    Q_OBJECT

public:
    explicit DataCollectionThread(QObject *parent = nullptr);
    ~DataCollectionThread();
    void startCollection();
    void stopCollection();

protected:
    void run() override;

signals:
    void dataReceived(const SensorData &data);
    void rawDataReceived(const QByteArray &data);
    void communicationStatusChanged(bool receiving); // 新增：通信状态变化信号

private:
    QAtomicInt m_running; // 使用原子操作确保线程安全

    // 性能监控变量
    QElapsedTimer m_performanceTimer;
    QAtomicInt m_totalFramesProcessed;
    QAtomicInt m_totalBytesReceived;

    quint8 calculateChecksum(const quint8 *data, int length);
    bool validateECUFrame(const ECUToGSFrame &frame); // 验证ECU→GS数据帧
    SensorData parseECUFrame(const ECUToGSFrame &frame); // 解析ECU数据帧为传感器数据
    int processDataBuffer(QByteArray &buffer); // 处理数据缓冲区的新函数，返回处理的帧数
};

// 数据传输线程类 - 专门处理GS→ECU指令发送，实现全双工通信
class DataTransmissionThread : public QThread {
    Q_OBJECT

public:
    explicit DataTransmissionThread(QObject *parent = nullptr);
    ~DataTransmissionThread();
    void startTransmission();
    void stopTransmission();
    void sendCommand(FlightCommand cmd); // 线程安全的指令发送
    void startManualTransmission(FlightCommand cmd); // 开始手动传输特定指令
    void stopManualTransmission(); // 停止手动传输

protected:
    void run() override;

signals:
    void commandSent(FlightCommand cmd);
    void transmissionError(const QString &error);

private:
    QAtomicInt m_running; // 使用原子操作确保线程安全
    QMutex m_commandMutex; // 指令队列互斥锁
    QQueue<FlightCommand> m_commandQueue; // 待发送指令队列
    QWaitCondition m_commandAvailable; // 指令可用条件变量

    // 手动传输控制
    QAtomicInt m_manualTransmissionActive; // 手动传输激活标志
    FlightCommand m_manualCommand; // 手动传输的指令
    QMutex m_manualCommandMutex; // 手动指令互斥锁

    // 性能监控变量
    QElapsedTimer m_performanceTimer;
    QAtomicInt m_totalCommandsSent;

    quint8 calculateChecksum(const quint8 *data, int length);
    GSToECUFrame buildGSFrame(FlightCommand cmd); // 构建GS→ECU指令帧
};

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    MainWindow(QWidget *parent = nullptr);
    ~MainWindow();

private slots:
    void onSerialPortChanged();
    void onConnectButtonClicked();
    void onFlightCommandClicked();
    void onDataCollectionToggled();
    void onDataReceived(const SensorData &data);
    void onRawDataReceived(const QByteArray &data);
    void updatePlots();
    void onTakeoffLEDTimeout();
    void onLandLEDTimeout();
    void onHoverLEDTimeout();
    void onReturnLEDTimeout();

    // 新增接收LED相关槽函数
    void onRxTakeoffLEDTimeout();
    void onRxLandLEDTimeout();
    void onRxHoverLEDTimeout();
    void onRxReturnLEDTimeout();
    void onRxDataBlink(); // 数据接收闪烁
    void onTransmissionBlink(); // 传输闪烁

    // 数据存储线程相关槽函数
    void onRecordingStarted(const QString &fileName);
    void onRecordingStopped();
    void onRecordingError(const QString &error);

    // 新增：通信状态监控槽函数
    void onCommunicationStatusChanged(bool receiving);
    void monitorThreadHealth(); // 线程健康监控

private:
    Ui::MainWindow *ui;

    // 串口相关
    QSerialPort *m_serialPort;
    QComboBox *m_portComboBox;
    QPushButton *m_connectButton;
    QLabel *m_connectionStatus;

    // 飞行指令按钮
    QPushButton *m_takeoffButton;
    QPushButton *m_landButton;
    QPushButton *m_hoverButton;
    QPushButton *m_returnButton;

    // 状态显示
    QLabel *m_flightStatus;
    QTextEdit *m_dataHistory;

    // 发送飞行状态指示灯（原有的）
    QLabel *m_takeoffLED;
    QLabel *m_landLED;
    QLabel *m_hoverLED;
    QLabel *m_returnLED;
    QLabel *m_commStatusLED;

    // 接收飞行状态指示灯（新增）
    QLabel *m_rxTakeoffLED;
    QLabel *m_rxLandLED;
    QLabel *m_rxHoverLED;
    QLabel *m_rxReturnLED;
    QLabel *m_rxDataLED; // 数据接收闪烁指示灯

    // 传输记录标签（新增）
    QLabel *m_lastTransmissionLabel;
    QLabel *m_lastReceivedLabel;

    // 发送指示灯定时器
    QTimer *m_takeoffLEDTimer;
    QTimer *m_landLEDTimer;
    QTimer *m_hoverLEDTimer;
    QTimer *m_returnLEDTimer;

    // 接收指示灯定时器（新增）
    QTimer *m_rxTakeoffLEDTimer;
    QTimer *m_rxLandLEDTimer;
    QTimer *m_rxHoverLEDTimer;
    QTimer *m_rxReturnLEDTimer;
    QTimer *m_rxDataBlinkTimer; // 数据接收闪烁定时器
    QTimer *m_transmissionBlinkTimer; // 传输闪烁定时器

    // 数据采集控制
    QPushButton *m_dataCollectionButton;
    bool m_isCollecting;

    // 传输控制 - 传输状态管理
    bool m_isTransmitting;
    bool m_autoStopTransmission; // 自动停止传输标志
    bool m_manualTransmissionMode; // 手动传输模式标志
    FlightCommand m_pendingCommand; // 待发送的指令
    bool m_commandTransmissionActive; // 当前是否有指令正在传输

    // 图表
    QCustomPlot *m_rpmPlot;
    QCustomPlot *m_throttlePlot;
    QCustomPlot *m_temperaturePlot;
    QCustomPlot *m_pressurePlot;

    // 数据处理 - 多线程架构实现全双工通信
    DataCollectionThread *m_dataThread; // 数据接收线程（ECU→GS）
    DataTransmissionThread *m_transmissionThread; // 数据发送线程（GS→ECU）
    DataStorageThread *m_storageThread; // 数据存储线程
    QTimer *m_plotUpdateTimer;
    QTimer *m_threadMonitorTimer; // 线程健康监控定时器

    // 通信状态监控
    QElapsedTimer m_lastDataReceivedTimer; // 最后接收数据时间
    bool m_isReceivingData; // 当前是否正在接收数据
    qint64 m_startTime; // 数据采集开始时间戳，用于时间基准重置

    // 数据存储 - 使用互斥锁保护的线程安全数据缓冲区
    QMutex m_dataBufferMutex;
    QVector<double> m_timeData;
    QVector<double> m_rpmData;
    QVector<double> m_throttleData;
    QVector<double> m_cylinderTempData;
    QVector<double> m_exhaustTempData;
    QVector<double> m_rotorTempData;
    QVector<double> m_intakeTempData;
    QVector<double> m_fuelPressureData;
    QVector<double> m_intakePressureData;

    // 新增：状态保护互斥锁
    QMutex m_stateMutex; // 保护应用程序状态变量
    QMutex m_uiUpdateMutex; // 保护UI更新操作

    // 当前飞行状态 - 用于状态指示灯持续显示
    FlightCommand m_currentFlightCommand;

    void setupUI();
    void setupSerialPort();
    void setupPlots();
    void setupStatusLEDs();
    void refreshSerialPorts();
    void sendFlightCommand(FlightCommand cmd);
    void addToHistory(const QString &message);
    void setLEDStatus(QLabel *led, bool active);
    void activateFlightLED(FlightCommand cmd);
    void activateReceivedFlightLED(FlightCommand cmd); // 新增：激活接收到的飞行指令LED
    void updateCommStatusLED(bool connected, bool receiving);
    void clearAllPlots(); // 清除所有图表数据的新函数
    void checkTransmissionStopCondition(FlightCommand receivedCmd); // 检查传输停止条件
    void blinkRxDataLED(); // 新增：数据接收闪烁
    void blinkTransmissionLED(); // 新增：传输闪烁
    void updateTransmissionRecord(FlightCommand cmd); // 新增：更新传输记录
    void startManualCommandTransmission(FlightCommand cmd); // 新增：开始手动指令传输
    void stopManualCommandTransmission(); // 新增：停止手动指令传输
};

#endif // MAINWINDOW_H
