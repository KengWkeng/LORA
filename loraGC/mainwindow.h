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
#include <QDateTime>
#include <QDir>
#include <QTextStream>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QDebug>
#include "qcustomplot.h"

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

// 数据存储线程类 - 专门处理文件I/O操作
class DataStorageThread : public QThread {
    Q_OBJECT

public:
    explicit DataStorageThread(QObject *parent = nullptr);
    ~DataStorageThread();

    void startRecording(const QString &fileName);
    void stopRecording();
    void addDataToQueue(const SensorData &data);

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
    QTextStream *m_csvStream;
    QFile *m_csvFile;

    void processDataQueue();
    void writeDataToCSV(const SensorData &data);
    void openCSVFile();
    void closeCSVFile();
};

// 数据采集线程类
class DataCollectionThread : public QThread {
    Q_OBJECT

public:
    explicit DataCollectionThread(QObject *parent = nullptr);
    ~DataCollectionThread();
    void setSerialPort(QSerialPort *port);
    void startCollection();
    void stopCollection();

protected:
    void run() override;

signals:
    void dataReceived(const SensorData &data);
    void rawDataReceived(const QByteArray &data);

private:
    QSerialPort *m_serialPort;
    QAtomicInt m_running; // 使用原子操作确保线程安全
    QMutex m_serialMutex; // 串口访问互斥锁，防止读写冲突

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
    void setSerialPort(QSerialPort *port);
    void startTransmission();
    void stopTransmission();
    void sendCommand(FlightCommand cmd); // 线程安全的指令发送

protected:
    void run() override;

signals:
    void commandSent(FlightCommand cmd);
    void transmissionError(const QString &error);

private:
    QSerialPort *m_serialPort;
    QAtomicInt m_running; // 使用原子操作确保线程安全
    QMutex m_serialMutex; // 串口访问互斥锁，防止读写冲突
    QMutex m_commandMutex; // 指令队列互斥锁
    QQueue<FlightCommand> m_commandQueue; // 待发送指令队列
    QWaitCondition m_commandAvailable; // 指令可用条件变量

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

    // 数据存储线程相关槽函数
    void onRecordingStarted(const QString &fileName);
    void onRecordingStopped();
    void onRecordingError(const QString &error);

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

    // 飞行状态指示灯
    QLabel *m_takeoffLED;
    QLabel *m_landLED;
    QLabel *m_hoverLED;
    QLabel *m_returnLED;
    QLabel *m_commStatusLED;

    // 指示灯定时器
    QTimer *m_takeoffLEDTimer;
    QTimer *m_landLEDTimer;
    QTimer *m_hoverLEDTimer;
    QTimer *m_returnLEDTimer;

    // 数据采集控制
    QPushButton *m_dataCollectionButton;
    bool m_isCollecting;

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

    void setupUI();
    void setupSerialPort();
    void setupPlots();
    void setupStatusLEDs();
    void refreshSerialPorts();
    void sendFlightCommand(FlightCommand cmd);
    void addToHistory(const QString &message);
    void setLEDStatus(QLabel *led, bool active);
    void activateFlightLED(FlightCommand cmd);
    void updateCommStatusLED(bool connected, bool receiving);
    void clearAllPlots(); // 清除所有图表数据的新函数
    void monitorThreadHealth(); // 监控线程健康状态的新函数
};

#endif // MAINWINDOW_H
