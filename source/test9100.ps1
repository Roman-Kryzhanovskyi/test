$ip = "192.168.0.49"
$port = 9100

try {
    $client = New-Object System.Net.Sockets.TcpClient
    $client.ReceiveTimeout = 3000
    $client.SendTimeout = 3000
    $client.Connect($ip, $port)
    Write-Host "OK: порт $port на $ip відкритий"

    $stream = $client.GetStream()
    $bytes = [System.Text.Encoding]::ASCII.GetBytes("HELLO_9100`n")
    $stream.Write($bytes, 0, $bytes.Length)
    $stream.Flush()
    Write-Host "Надіслано $($bytes.Length) байт"

    $client.Close()
} catch {
    Write-Host "FAIL: $($_.Exception.Message)"
}
pause