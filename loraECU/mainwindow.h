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
#include <QSlider>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QRadioButton>
#include <QButtonGroup>
#include <QGroupBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QFormLayout>
#include <QDebug>
#include <QtMath>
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

// 波形生成类型
enum WaveformType {
    WAVE_SINE,      // 正弦波
    WAVE_TRIANGLE   // 三角波
};

// 数据传输线程类
class DataTransmissionThread : public QThread {
    Q_OBJECT

public:
    explicit DataTransmissionThread(QObject *parent = nullptr);
    ~DataTransmissionThread();
    void setSerialPort(QSerialPort *port);
    void startTransmission();
    void stopTransmission();
    void setTransmissionInterval(int intervalMs);
    void setSensorData(const SensorData &data);

protected:
    void run() override;

signals:
    void commandReceived(FlightCommand cmd);
    void rawDataTransmitted(const QByteArray &data);

private:
    QSerialPort *m_serialPort;
    bool m_running;
    QMutex m_mutex;
    int m_transmissionInterval;
    SensorData m_currentSensorData;

    quint8 calculateChecksum(const quint8 *data, int length);
    void sendSensorData(); // 发送ECU→GS数据帧
    ECUToGSFrame buildECUFrame(const SensorData &data); // 构建ECU→GS数据帧
};

// 数据接收线程类 - 专门处理GS→ECU指令接收，实现真正的全双工通信
class DataReceiveThread : public QThread {
    Q_OBJECT

public:
    explicit DataReceiveThread(QObject *parent = nullptr);
    ~DataReceiveThread();
    void setSerialPort(QSerialPort *port);
    void startReceiving();
    void stopReceiving();

    // 性能统计获取函数
    int getTotalBytesReceived() const { return m_totalBytesReceived.loadAcquire(); }
    int getTotalFramesReceived() const { return m_totalFramesReceived.loadAcquire(); }
    int getTotalFrameErrors() const { return m_totalFrameErrors.loadAcquire(); }

protected:
    void run() override;

signals:
    void commandReceived(FlightCommand cmd);
    void receiveError(const QString &error);

private:
    QSerialPort *m_serialPort;
    QAtomicInt m_running; // 使用原子操作确保线程安全
    QMutex m_serialMutex; // 串口访问互斥锁
    QByteArray m_receiveBuffer; // 接收数据缓冲区

    // 性能统计变量
    QAtomicInt m_totalBytesReceived; // 总接收字节数
    QAtomicInt m_totalFramesReceived; // 总接收帧数
    QAtomicInt m_totalFrameErrors; // 总帧错误数

    quint8 calculateChecksum(const quint8 *data, int length);
    bool parseGSFrame(const QByteArray &data, FlightCommand &cmd); // 解析GS→ECU指令帧
    void processReceiveBuffer(); // 处理接收缓冲区中的完整帧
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
    void onTransmissionToggled();
    void onManualValueChanged();
    void onWaveformModeChanged();
    void onWaveformParameterChanged();
    void onCommandReceived(FlightCommand cmd);
    void onRawDataTransmitted(const QByteArray &data);
    void updateSensorData();
    void updatePlots();
    void onTakeoffLEDTimeout();
    void onLandLEDTimeout();
    void onHoverLEDTimeout();
    void onReturnLEDTimeout();

    // 新增发送LED相关槽函数
    void onTxTakeoffLEDTimeout();
    void onTxLandLEDTimeout();
    void onTxHoverLEDTimeout();
    void onTxReturnLEDTimeout();
    void onRxBlink(); // 接收闪烁

private:
    Ui::MainWindow *ui;

    // 串口相关
    QSerialPort *m_serialPort;
    QComboBox *m_portComboBox;
    QComboBox *m_baudRateComboBox;
    QComboBox *m_dataBitsComboBox;
    QComboBox *m_parityComboBox;
    QComboBox *m_stopBitsComboBox;
    QPushButton *m_connectButton;
    QLabel *m_connectionStatus;

    // 操作模式控制
    QRadioButton *m_manualModeRadio;
    QRadioButton *m_autoModeRadio;
    QButtonGroup *m_modeButtonGroup;

    // 手动控制滑块
    QSlider *m_rpmSlider;
    QSlider *m_throttleSlider;
    QSlider *m_cylinderTempSlider;
    QSlider *m_exhaustTempSlider;
    QSlider *m_rotorTempSlider;
    QSlider *m_intakeTempSlider;
    QSlider *m_fuelPressureSlider;
    QSlider *m_intakePressureSlider;

    // 手动控制数值显示
    QLabel *m_rpmLabel;
    QLabel *m_throttleLabel;
    QLabel *m_cylinderTempLabel;
    QLabel *m_exhaustTempLabel;
    QLabel *m_rotorTempLabel;
    QLabel *m_intakeTempLabel;
    QLabel *m_fuelPressureLabel;
    QLabel *m_intakePressureLabel;

    // 自动模式控制
    QComboBox *m_waveformTypeCombo;
    QDoubleSpinBox *m_frequencySpinBox;
    QSpinBox *m_amplitudeSpinBox;
    QSpinBox *m_offsetSpinBox;

    // 传输控制
    QPushButton *m_transmissionButton;
    QSpinBox *m_intervalSpinBox;
    bool m_isTransmitting;

    // 状态显示
    QLabel *m_flightStatus;
    QTextEdit *m_dataHistory;

    // 接收飞行状态指示灯（原有的，显示接收到的指令）
    QLabel *m_takeoffLED;
    QLabel *m_landLED;
    QLabel *m_hoverLED;
    QLabel *m_returnLED;
    QLabel *m_transmissionLED;

    // 发送飞行状态指示灯（新增，显示当前已发送的指令）
    QLabel *m_txTakeoffLED;
    QLabel *m_txLandLED;
    QLabel *m_txHoverLED;
    QLabel *m_txReturnLED;
    QLabel *m_rxBlinkLED; // 接收闪烁指示灯

    // 指令记录标签（新增）
    QLabel *m_lastReceivedCommandLabel;
    QLabel *m_lastSentCommandLabel;

    // 接收指示灯定时器
    QTimer *m_takeoffLEDTimer;
    QTimer *m_landLEDTimer;
    QTimer *m_hoverLEDTimer;
    QTimer *m_returnLEDTimer;
    QTimer *m_transmissionBlinkTimer;

    // 发送指示灯定时器（新增）
    QTimer *m_txTakeoffLEDTimer;
    QTimer *m_txLandLEDTimer;
    QTimer *m_txHoverLEDTimer;
    QTimer *m_txReturnLEDTimer;
    QTimer *m_rxBlinkTimer; // 接收闪烁定时器

    // 图表
    QCustomPlot *m_rpmPlot;
    QCustomPlot *m_throttlePlot;
    QCustomPlot *m_temperaturePlot;
    QCustomPlot *m_pressurePlot;

    // 数据处理 - 多线程架构实现全双工通信
    DataTransmissionThread *m_dataThread; // 数据发送线程（ECU→GS）
    DataReceiveThread *m_receiveThread; // 数据接收线程（GS→ECU）
    QTimer *m_dataUpdateTimer;
    QTimer *m_plotUpdateTimer;
    QTimer *m_threadMonitorTimer; // 线程健康监控定时器

    // 当前传感器数据
    SensorData m_currentData;

    // 当前飞行状态 - 用于状态指示灯持续显示
    FlightCommand m_currentFlightCommand;

    // 自动模式波形生成
    double m_waveformTime;
    WaveformType m_waveformType;
    double m_waveformFrequency;
    int m_waveformAmplitude;
    int m_waveformOffset;

    // 数据存储（用于绘图）- 使用互斥锁保护的线程安全数据缓冲区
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

    void setupUI();
    void setupSerialPort();
    void setupPlots();
    void setupStatusLEDs();
    void refreshSerialPorts();
    void updateManualControls();
    void generateWaveformData();
    void addToHistory(const QString &message);
    double generateWaveformValue(double time, double frequency, int amplitude, int offset, WaveformType type);
    void setLEDStatus(QLabel *led, bool active);
    void activateFlightLED(FlightCommand cmd);
    void activateSentFlightLED(FlightCommand cmd); // 新增：激活已发送的飞行指令LED
    void updateCommStatusLED(bool connected, bool receiving);
    void clearAllPlots(); // 清除所有图表数据的新函数
    void monitorThreadHealth(); // 监控线程健康状态的新函数
    void blinkRxLED(); // 新增：接收闪烁
    void updateCommandRecord(FlightCommand cmd, bool isReceived); // 新增：更新指令记录
};

#endif // MAINWINDOW_H
